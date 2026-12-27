// SPDX-License-Identifier: GPL-2.0-or-later
#include "THeadlessSession.h"
#include "TerminalOutput.h"
#include "CredentialManager.h"
#include "Host.h"
#include "SecureStringUtils.h"

#include <QCommandLineParser>
#include <QDir>
#include <QGuiApplication>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSocketNotifier>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <memory>
#include <optional>
#include <sys/signalfd.h>
#include <termios.h>
#include <unistd.h>
#include <utility>

namespace {

void writeBytes(const QByteArray& bytes)
{
    std::fwrite(bytes.constData(), 1, bytes.size(), stdout);
    std::fflush(stdout);
}

void write(const QString& line)
{
    writeBytes(line.toUtf8() + '\n');
}

QString luaString(const QString& text)
{
    QString result = QStringLiteral("\"");
    for (const auto c : text.toUtf8()) {
        result += QStringLiteral("\\%1").arg(static_cast<unsigned char>(c), 3, 10, QLatin1Char('0'));
    }
    return result + QLatin1Char('"');
}

class TTerminalEcho
{
public:
    ~TTerminalEcho() { setHidden(false); }

    bool setHidden(bool hidden)
    {
        if (!isatty(STDIN_FILENO) || hidden == mSaved.has_value()) {
            return true;
        }
        termios mode{};
        if (tcgetattr(STDIN_FILENO, &mode) != 0) {
            return false;
        }
        constexpr tcflag_t mask = ECHO | ECHONL;
        const auto previous = mode.c_lflag & mask;
        mode.c_lflag = (mode.c_lflag & ~mask) | (hidden ? 0 : *mSaved);
        if (tcsetattr(STDIN_FILENO, TCSANOW, &mode) != 0) {
            return false;
        }
        mSaved = hidden ? std::optional<tcflag_t>(previous) : std::nullopt;
        return true;
    }

private:
    std::optional<tcflag_t> mSaved;
};

enum class Link { offline, connecting, connected };

struct Role
{
    explicit Role(QString profile)
    : name(std::move(profile))
    {
    }
    QString name;
    std::unique_ptr<THeadlessSession> session;
    Link link = Link::offline;
    bool hidden = false;
};

class TPartyTerminal : public QObject
{
public:
    explicit TPartyTerminal(TerminalOutput::ColourMode colourMode)
    : mRoles{Role(QStringLiteral("tank")), Role(QStringLiteral("deal")), Role(QStringLiteral("heal1")), Role(QStringLiteral("heal2")), Role(QStringLiteral("heal3"))}
    , mColourMode(colourMode)
    {
    }

    bool start(const QString& directory, const QString& host, int port, bool offline)
    {
        mOptions.configDir = directory;
        mOptions.host = host;
        mOptions.port = port;
        mOptions.tls = false;
        mOptions.connect = false;
        for (auto& role : mRoles) {
            role.session = std::make_unique<THeadlessSession>();
            connectRole(role);
            if (!load(role)) {
                return false;
            }
        }
        if (!offline) {
            for (auto& role : mRoles) {
                runLua(role, QStringLiteral("reconnect()"));
            }
        }
        write(QStringLiteral("[party] Ready. :help lists commands; selected: tank."));
        return true;
    }

    void startInput()
    {
        mInput = std::make_unique<QSocketNotifier>(STDIN_FILENO, QSocketNotifier::Read);
        connect(mInput.get(), &QSocketNotifier::activated, this, [this] {
            readInput();
        });
    }

    bool shutdown()
    {
        mStopping = true;
        mInput.reset();
        bool saved = true;
        for (auto& role : mRoles) {
            if (role.session && role.session->host() && !role.session->shutdown(true)) {
                report(role, role.session->errorString());
                saved = false;
            }
            if (role.session) {
                QObject::disconnect(role.session.get(), nullptr, this, nullptr);
            }
        }
        return saved;
    }

private:
    enum class AccountInput { none, login, password };

    bool load(Role& role)
    {
        auto options = mOptions;
        options.profile = role.name;
        if (role.session->start(options) != THeadlessSession::StartResult::started || !role.session->setAutoReconnect(false)) {
            report(role, role.session->errorString());
            return false;
        }
        return runLua(role, QStringLiteral("dofile('play/lua/party/bootstrap.lua')"));
    }

    void report(const Role& role, const QString& text) const { write(QStringLiteral("[%1] %2").arg(role.name, text)); }

    bool visible(const Role& role) const { return !mView || mView == &role || mControlOutput == &role; }

    void showLocal(const Role& role, const QString& text) const
    {
        if (!visible(role)) {
            return;
        }
        auto lines = text.split(QChar::LineFeed);
        if (text.endsWith(QChar::LineFeed)) {
            lines.removeLast();
        }
        for (const auto& line : std::as_const(lines)) {
            report(role, line);
        }
    }

    void connectRole(Role& role)
    {
        auto* session = role.session.get();
        connect(session, &THeadlessSession::outputLine, this, [this, &role](const QString&, const QString& text, bool, const TerminalOutput::TextRuns& runs) {
            if (visible(role)) {
                const auto prefix = QStringLiteral("[%1] ").arg(role.name).toUtf8();
                writeBytes(prefix + TerminalOutput::renderText(text, runs, mColourMode) + '\n');
            }
        });
        connect(session, &THeadlessSession::localText, this, [this, &role](const QString&, const QString& text) {
            showLocal(role, text);
        });
        connect(session, &THeadlessSession::connecting, this, [this, &role] {
            setLink(role, Link::connecting);
        });
        connect(session, &THeadlessSession::connected, this, [this, &role] {
            setLink(role, Link::connected);
        });
        connect(session, &THeadlessSession::disconnected, this, [this, &role] {
            setLink(role, Link::offline);
        });
        connect(session, &THeadlessSession::quitRequested, this, [this, &role] {
            setLink(role, Link::offline);
        });
        connect(session, &THeadlessSession::hiddenInputWanted, this, [this, &role](const QString&, bool hidden) {
            role.hidden = hidden;
            if (&role == mSelected) {
                updateEcho();
            }
        });
    }

    static QString linkName(Link link)
    {
        switch (link) {
        case Link::offline:
            return QStringLiteral("offline");
        case Link::connecting:
            return QStringLiteral("connecting");
        case Link::connected:
            return QStringLiteral("connected");
        }
        return {};
    }

    void setLink(Role& role, Link link)
    {
        if (role.link == link) {
            return;
        }
        role.link = link;
        report(role, linkName(link));
        if (link == Link::offline) {
            role.hidden = false;
            if (&role == mSelected) {
                updateEcho();
            }
        }
    }

    void updateEcho()
    {
        mEchoReady = mTerminalEcho.setHidden(mAccountInput == AccountInput::password || mSelected->hidden);
        if (!mEchoReady) {
            report(*mSelected, QStringLiteral("Could not change terminal echo."));
        }
    }

    Role* findRole(const QString& name)
    {
        const auto found = std::find_if(mRoles.begin(), mRoles.end(), [&name](const Role& role) {
            return role.name == name;
        });
        return found == mRoles.end() ? nullptr : &*found;
    }

    Role* target(const QString& name)
    {
        auto* role = name.isEmpty() ? mSelected : findRole(name);
        if (!role) {
            write(QStringLiteral("[party] Unknown role; see :roles."));
        }
        return role;
    }

    bool runLua(Role& role, const QString& code)
    {
        const QScopedValueRollback showReplies(mControlOutput, static_cast<const Role*>(&role));
        if (role.session->runLua(code)) {
            return true;
        }
        report(role, role.session->errorString());
        return false;
    }

    void send(Role& role, const QString& line, bool selectedInput)
    {
        if (role.link != Link::connected) {
            report(role, QStringLiteral("Not connected; no command sent."));
        } else if (role.hidden && (!selectedInput || !mEchoReady)) {
            report(role, QStringLiteral("Select this role before entering hidden input."));
        } else if (!(role.hidden ? role.session->submitHiddenInput(line) : role.session->submit(line))) {
            report(role, role.session->errorString());
        }
    }

    void select(const QString& name)
    {
        if (name.isEmpty()) {
            report(*mSelected, QStringLiteral("selected"));
        } else if (auto* role = target(name)) {
            mSelected = role;
            updateEcho();
            report(*mSelected, QStringLiteral("selected"));
        }
    }

    static std::pair<QString, QString> split(const QString& text)
    {
        const auto space = text.indexOf(QLatin1Char(' '));
        return space < 0 ? std::pair<QString, QString>{text, {}} : std::pair<QString, QString>{text.left(space), text.mid(space + 1)};
    }

    void handle(QString line)
    {
        if (line.contains(QChar::Null)) {
            write(QStringLiteral("[party] Ignored input containing NUL."));
            if (mAccountInput != AccountInput::none) {
                SecureStringUtils::secureStringClear(line);
                cancelAccount();
            }
            return;
        }
        if (mAccountInput == AccountInput::login) {
            setAccountLogin(line);
            return;
        }
        if (mAccountInput == AccountInput::password) {
            saveAccountPassword(std::move(line));
            return;
        }
        const auto [command, rest] = split(line);
        if (command == QStringLiteral(":use")) {
            select(rest.trimmed());
        } else if (line.startsWith(QStringLiteral("::"))) {
            send(*mSelected, line.mid(1), true);
        } else if (!line.startsWith(QLatin1Char(':'))) {
            send(*mSelected, line, true);
        } else if (command == QStringLiteral(":help")) {
            write(QStringLiteral(":roles | :use ROLE | :view ROLE|all | :send ROLE COMMAND | :connect [ROLE] | :disconnect [ROLE]\n"
                                 ":account ROLE | :accounts | :state [ROLE] | :event ROLE TOPIC [TEXT] | :reload [ROLE|all] | :quit"));
        } else if (command == QStringLiteral(":roles")) {
            for (const auto& role : mRoles) {
                report(role, linkName(role.link) + (&role == mSelected ? QStringLiteral(" (selected)") : QString()) + (role.hidden ? QStringLiteral(" (hidden input)") : QString()));
            }
        } else if (command == QStringLiteral(":view")) {
            if (rest == QStringLiteral("all")) {
                mView = nullptr;
            } else if (!rest.isEmpty()) {
                if (auto* role = target(rest.trimmed())) {
                    mView = role;
                }
            }
            write(QStringLiteral("[party] Viewing: %1").arg(mView ? mView->name : QStringLiteral("all")));
        } else if (command == QStringLiteral(":send")) {
            const auto [name, text] = split(rest.trimmed());
            if (name.isEmpty() || text.isEmpty()) {
                write(QStringLiteral("[party] Usage: :send ROLE COMMAND"));
            } else if (auto* role = target(name)) {
                send(*role, text, false);
            }
        } else if (command == QStringLiteral(":account")) {
            if (rest.trimmed().isEmpty()) {
                write(QStringLiteral("[party] Usage: :account ROLE"));
            } else if (auto* role = target(rest.trimmed())) {
                beginAccount(*role);
            }
        } else if (command == QStringLiteral(":accounts")) {
            for (const auto& role : mRoles) {
                const QString login = role.session && role.session->host() ? role.session->host()->getLogin() : QString();
                report(role, login.isEmpty() ? QStringLiteral("no login name saved") : QStringLiteral("login: %1").arg(login));
            }
        } else if (command == QStringLiteral(":connect") || command == QStringLiteral(":disconnect")) {
            if (auto* role = target(rest.trimmed())) {
                if (command == QStringLiteral(":connect")) {
                    if (role->link == Link::offline) {
                        if (role->session->host() || load(*role)) {
                            runLua(*role, QStringLiteral("reconnect()"));
                        }
                    } else {
                        report(*role, linkName(role->link));
                    }
                } else {
                    runLua(*role, QStringLiteral("disconnect()"));
                }
            }
        } else if (command == QStringLiteral(":state")) {
            const auto name = rest.trimmed();
            if (name.isEmpty() || findRole(name)) {
                runLua(*mSelected, QStringLiteral("party.showState(%1)").arg(luaString(name)));
            } else {
                target(name);
            }
        } else if (command == QStringLiteral(":event")) {
            const auto [name, event] = split(rest.trimmed());
            const auto [topic, data] = split(event);
            if (name.isEmpty() || topic.isEmpty()) {
                write(QStringLiteral("[party] Usage: :event ROLE TOPIC [TEXT]"));
            } else if (target(name)) {
                runLua(*mSelected, QStringLiteral("party.sendEvent(%1,%2,%3)").arg(luaString(name), luaString(topic), luaString(data)));
            }
        } else if (command == QStringLiteral(":reload")) {
            if (rest.trimmed() == QStringLiteral("all")) {
                for (auto& role : mRoles) {
                    runLua(role, QStringLiteral("party.reload()"));
                }
            } else if (auto* role = target(rest.trimmed())) {
                runLua(*role, QStringLiteral("party.reload()"));
            }
        } else if (command == QStringLiteral(":quit")) {
            stop();
        } else {
            write(QStringLiteral("[party] Unknown local command; see :help."));
        }
    }

    void beginAccount(Role& role)
    {
        if (!role.session || !role.session->host()) {
            report(role, QStringLiteral("The profile is not open."));
            return;
        }
        mAccountRole = &role;
        mAccountInput = AccountInput::login;
        report(role, QStringLiteral("Login name (stored in this profile):"));
    }

    void setAccountLogin(const QString& login)
    {
        Role* role = mAccountRole;
        if (login.trimmed().isEmpty()) {
            if (role) {
                report(*role, QStringLiteral("Login name cannot be empty; account setup cancelled."));
            }
            cancelAccount();
            return;
        }
        if (!role || !role->session || !role->session->host()) {
            cancelAccount();
            return;
        }
        mAccountLogin = login.trimmed();
        mAccountInput = AccountInput::password;
        updateEcho();
        if (!mEchoReady) {
            report(*role, QStringLiteral("Could not hide terminal input; account setup cancelled."));
            cancelAccount();
            return;
        }
        report(*role, QStringLiteral("Password (input hidden):"));
    }

    void saveAccountPassword(QString password)
    {
        Role* role = mAccountRole;
        const QString login = mAccountLogin;
        mAccountLogin.clear();
        mAccountInput = AccountInput::none;
        mAccountRole = nullptr;
        updateEcho();
        if (password.isEmpty()) {
            SecureStringUtils::secureStringClear(password);
            if (role) {
                report(*role, QStringLiteral("An empty password was not saved."));
            }
            return;
        }
        if (!role || !role->session || !role->session->host()) {
            SecureStringUtils::secureStringClear(password);
            write(QStringLiteral("[party] Profile closed before the password could be saved."));
            return;
        }

        const QString roleName = role->name;
        auto secret = std::shared_ptr<QString>(new QString(std::move(password)), [](QString* value) {
            SecureStringUtils::secureStringClear(*value);
            delete value;
        });
        auto* manager = new CredentialManager(this);
        const QPointer<TPartyTerminal> self(this);
        ++mPendingCredentialWrites;
        manager->storePassword(roleName, QStringLiteral("character"), *secret, [self, manager, roleName, login, secret](bool success, const QString& error) {
            manager->deleteLater();
            if (!self) {
                return;
            }
            --self->mPendingCredentialWrites;
            auto* targetRole = self->findRole(roleName);
            if (!success) {
                if (targetRole) {
                    self->report(*targetRole, QStringLiteral("Password could not be stored: %1").arg(error));
                }
            } else if (!targetRole || !targetRole->session || !targetRole->session->setLogin(login) || !targetRole->session->setPassword(*secret)) {
                write(QStringLiteral("[party] Password was stored, but the open profile could not be updated."));
            } else {
                self->report(*targetRole, QStringLiteral("Account saved; Mudlet automatic login is ready."));
            }
            if (self->mStopWhenCredentialsStored && !self->mPendingCredentialWrites) {
                self->stop();
            }
        });
    }

    void cancelAccount()
    {
        mAccountRole = nullptr;
        mAccountLogin.clear();
        mAccountInput = AccountInput::none;
        updateEcho();
    }

    void stop()
    {
        if (mPendingCredentialWrites) {
            mStopWhenCredentialsStored = true;
            write(QStringLiteral("[party] Waiting for the credential store to finish."));
            return;
        }
        mStopping = true;
        QCoreApplication::quit();
    }

    void readInput()
    {
        std::array<char, 4096> buffer;
        const auto count = ::read(STDIN_FILENO, buffer.data(), buffer.size());
        if (count <= 0) {
            if (count == 0 || (errno != EINTR && errno != EAGAIN)) {
                mInput->setEnabled(false);
                stop();
            }
            return;
        }
        // A Lua callback may pump Qt events. Do not process another input line inside it.
        mInput->setEnabled(false);
        for (ssize_t i = 0; i < count && !mStopping; ++i) {
            if (buffer[i] == '\n') {
                if (!mDiscardLine) {
                    if (mPending.endsWith('\r')) {
                        mPending.chop(1);
                    }
                    QString line = QString::fromUtf8(mPending);
                    SecureStringUtils::secureByteArrayClear(mPending);
                    handle(std::move(line));
                }
                SecureStringUtils::secureByteArrayClear(mPending);
                mDiscardLine = false;
            } else if (!mDiscardLine) {
                if (mPending.size() >= 65536) {
                    write(QStringLiteral("[party] Input line too long; ignored."));
                    mDiscardLine = true;
                    SecureStringUtils::secureByteArrayClear(mPending);
                } else {
                    mPending.append(buffer[i]);
                }
            }
        }
        mInput->setEnabled(!mStopping);
    }

    std::array<Role, 5> mRoles;
    const TerminalOutput::ColourMode mColourMode;
    THeadlessSession::Options mOptions;
    Role* mSelected = &mRoles.front();
    const Role* mView = nullptr;
    const Role* mControlOutput = nullptr;
    TTerminalEcho mTerminalEcho;
    std::unique_ptr<QSocketNotifier> mInput;
    QByteArray mPending;
    bool mDiscardLine = false;
    bool mEchoReady = true;
    bool mStopping = false;
    AccountInput mAccountInput = AccountInput::none;
    Role* mAccountRole = nullptr;
    QString mAccountLogin;
    int mPendingCredentialWrites = 0;
    bool mStopWhenCredentialsStored = false;
};
}

int main(int argc, char* argv[])
{
    sigset_t blockedSignals;
    sigemptyset(&blockedSignals);
    sigaddset(&blockedSignals, SIGINT);
    sigaddset(&blockedSignals, SIGTERM);
    sigaddset(&blockedSignals, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &blockedSignals, nullptr) != 0) {
        std::perror("sigprocmask");
        return 1;
    }
    std::signal(SIGPIPE, SIG_IGN);
    const auto signalFd = signalfd(-1, &blockedSignals, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signalFd < 0) {
        std::perror("signalfd");
        return 1;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("Mudlet"));
    app.setApplicationName(QStringLiteral("Mudlet"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Five Gangho profiles in one Mudlet process"));
    parser.addHelpOption();
    const QCommandLineOption directory(QStringLiteral("config-dir"), QStringLiteral("Separate party profile directory"), QStringLiteral("path"));
    const QCommandLineOption host(QStringLiteral("host"), QStringLiteral("Game or test server"), QStringLiteral("host"), QStringLiteral("toox.co.kr"));
    const QCommandLineOption port(QStringLiteral("port"), QStringLiteral("Server port"), QStringLiteral("port"), QStringLiteral("5800"));
    const QCommandLineOption offline(QStringLiteral("offline"), QStringLiteral("Load all profiles without connecting"));
    const QCommandLineOption color(QStringLiteral("color"), QStringLiteral("Game output colour: auto, always or never"), QStringLiteral("when"), QStringLiteral("auto"));
    parser.addOptions({directory, host, port, offline, color});
    parser.process(app);
    bool validPort = false;
    const auto number = parser.value(port).toInt(&validPort);
    if (!parser.isSet(directory) || parser.value(directory).isEmpty() || !validPort || number < 1 || number > 65535) {
        std::fputs("A --config-dir and a valid port are required. See --help.\n", stderr);
        return 2;
    }

    const auto colourMode = TerminalOutput::colourMode(parser.value(color), ::isatty(STDOUT_FILENO));
    if (!colourMode) {
        std::fputs("--color takes auto, always or never.\n", stderr);
        return 2;
    }
    TPartyTerminal party(*colourMode);
    QSocketNotifier stopSignal(signalFd, QSocketNotifier::Read);
    stopSignal.setEnabled(false);
    QObject::connect(&stopSignal, &QSocketNotifier::activated, &app, [&] {
        stopSignal.setEnabled(false);
        signalfd_siginfo record{};
        if (::read(signalFd, &record, sizeof(record)) > 0) {
            app.quit();
        }
    });
    auto result = 1;
    if (party.start(QDir(parser.value(directory)).absolutePath(), parser.value(host), number, parser.isSet(offline))) {
        party.startInput();
        stopSignal.setEnabled(true);
        result = app.exec();
    }
    const auto saved = party.shutdown();
    stopSignal.setEnabled(false);
    ::close(signalFd);
    return saved ? result : 1;
}
