# 강호무림 · Mudlet Headless

기존 GHMUD와 별도의 프로젝트다. 계정·지도·자동화·운영 세션을 공유하지 않는다. 이 체크아웃의 기반은 Mudlet `development`의 `d215ec5947925d17b9c2f77dd0e4d263010f6a6d`다.

## SSH 플레이

```bash
ssh -t devbox '~/project/mudlet/play/party'
```

한 Mudlet 프로세스가 `tank`, `deal`, `heal1`, `heal2`, `heal3` 프로필을 열고 강호무림 `toox.co.kr:5800`에 각각 Telnet으로 접속한다. 최초 선택 역할은 `tank`, 최초 출력 보기는 `all`이다. 출력 앞의 `[역할]`로 구분한다.

게임 출력은 Mudlet이 해석한 색상과 문자 스타일을 SSH·tmux 터미널에 표시한다. Lua Trigger에는 기존처럼 ANSI 제어 코드 없이 해석된 문자열이 전달된다. 터미널에서는 기본으로 색상을 사용하고, `COLORTERM=truecolor` 또는 `24bit`이면 RGB, 그 외에는 256색으로 출력한다. 기본색은 터미널 테마를 따르며 깜빡임 등 일부 스타일과 RGB 표시는 터미널·tmux 지원에 따라 달라질 수 있다. 파일·파이프, 비어 있지 않은 `NO_COLOR`, `TERM=dumb`은 기본적으로 평문이다. 새 세션을 시작할 때 `GANGHO_COLOR=always` 또는 `GANGHO_COLOR=never`로 덮어쓸 수 있다(실행 파일 옵션은 `--color always|never|auto`).

| 입력 | 동작 |
|---|---|
| `:roles` | 역할별 연결 상태, 선택 역할, 숨김 입력 여부 확인 |
| `:use heal2` | 이후 일반 입력을 `heal2`로 전달 |
| `:send deal <명령>` | 선택을 바꾸지 않고 딜러에게 명령 하나 전달 |
| `:account tank` | 해당 역할 계정 등록·수정. 아이디 입력 후 비밀번호는 터미널에 표시되지 않음 |
| `:accounts` | 다섯 프로필에 저장된 아이디 확인 |
| `:view tank` / `:view all` | 앞으로 표시할 출력을 탱커만 / 전체로 전환. 명령 대상은 바뀌지 않음 |
| `:disconnect heal1` / `:connect heal1` | 해당 역할만 끊기 / 다시 연결. 역할 생략 시 선택 역할 |
| `:state` / `:state tank` | 전체 / 지정 역할의 마지막 공용 상태 보기 |
| `:event heal3 example 메모` | 힐러 3의 Lua에만 로컬 이벤트 전달. 게임 명령 아님 |
| `:reload` / `:reload heal1` / `:reload all` | 선택 / 지정 / 전체 역할의 Lua 갱신 |
| `:quit` | 파티 실행기 종료·프로필 저장 |

콜론으로 시작하는 문장을 게임에 보내려면 `::`로 시작한다. `connected`는 TCP 연결이며 로그인 완료가 아니다. `:account ROLE`을 `tank`, `deal`, `heal1`, `heal2`, `heal3` 각각 실행해 계정을 등록한다. 아이디는 각 Mudlet 프로필 설정에, 비밀번호는 기존 `CredentialManager`가 선택한 키체인 또는 프로필 암호화 저장소에 저장된다. 비밀번호는 명령행 인자·Lua 파일·파티 공용 상태에 넣지 않는다. `:accounts`는 비밀번호를 읽지 않고 저장된 아이디만 보여준다.

강호무림 전용 Lua Trigger가 첫 `엔터를 누르십시요.`와 마지막 `엔터키를 누르세요....`를 처리한다. 아이디·비밀번호 전송은 Mudlet 프로필 자동 로그인이 담당하므로 별도 Lua Trigger와 중복되지 않는다. 서버가 숨김 입력을 알리지 않으면 게임 쪽 비밀번호가 보일 수 있고, 게임 서버 연결 자체는 암호화하지 않는다.

첫 실행은 전용 tmux 세션을 만들고 이후 실행은 **같은 파티 세션에 붙는다**. **Ctrl-b, d**로 분리하면 SSH를 끊어도 연결은 유지된다. `play/party start`는 붙지 않고 시작, `play/party attach`는 이미 열린 세션에만 붙기, `play/party direct`는 tmux 없이 실행이다. 서버 연결이 끊긴 역할은 수동으로 다시 연결한다. 재부팅 자동 시작은 설정하지 않았다.

파티 프로필·잠금은 `.local/gangho-party/`에, tmux 소켓은 `mudlet-gangho-party`에 격리한다. 기존 단일 프로필 실행기는 `play/gangho`, 프로필은 `.local/gangho/`다. 같은 게임 계정을 두 환경에 동시에 로그인하지 않는다.

## Lua 수정

[`lua/party/main.lua`](lua/party/main.lua)를 수정하고 실행 중인 터미널에서 역할을 지정해 `:reload`한다. 파일은 `function(scope, party, alias)` 등록 함수를 반환한다. `party.role`로 해당 프로필을 구분한다. `scope`를 `registerNamedTrigger`, `registerNamedRegexTrigger`, `registerNamedTimer`, `registerNamedEventHandler`에 전달하고, 별칭은 인자로 받은 `alias(pattern, callback)`로 등록하면 갱신 때 정리된다. 문법 오류는 기존 등록을 건드리지 않고, 등록 함수 오류는 기존 등록 복원을 시도한다. 임의의 Lua 부작용까지 되돌리지는 않는다.

보조 파일은 `dofile("play/lua/observe.lua")`처럼 불러올 수 있다. 파일 최상위에서는 전송·타이머 생성 등 부작용을 만들지 않는다. scope 밖의 객체는 만든 스크립트가 직접 정리한다. 단일 프로필의 사용자 파일은 [`lua/main.lua`](lua/main.lua)다. 기본 제공 파일에는 사냥·전투·회복·이동 자동화가 없다.

### 파티 상태와 이벤트

- `party.set(key, value)`는 **자기 역할**의 값을 게시한다. 값은 문자열·유한한 숫자·불리언, `nil`은 삭제다. 다른 역할의 Lua는 `party.get(role, key)`와 `party.snapshot()`으로 본다. `connected`는 실행 시점의 Mudlet 연결 이벤트가 관리하는 예약 키다.
- `gangho.state` 핸들러 인자는 `(_, role, key, value)`다. 수치가 같아도 새 관측을 게시하면 다시 발생한다. `gangho.reset`은 `(_, role, connected)`이며 연결 전환 또는 프로필 종료 때 이전 관측을 비운다. 최신 상태는 메모리에만 있고, 초기 합류 프로필은 현재 값을 요청한다.
- `party.sendEvent("heal2", "notice", value)`는 `heal2`에서만 `gangho.event.notice`를 일으킨다. 핸들러 인자는 `(_, senderRole, value)`다. 수신 확인·자동 재전송·게임 명령 실행은 이 API에 넣지 않았다.
- 다섯 프로필의 Lua는 같은 앱 스레드에서 실행된다. 이벤트 핸들러에서 긴 반복·동기 I/O를 피하고, 지연 작업은 Mudlet Timer를 쓴다. 공용 IPC나 브로커를 따로 실행하지 않는다.

## 지도와 사냥 개발 방향

기존 GHMUD 지도를 가져오지 않고 **TinTin Mapper와 Mudlet Mapper 모두에 의존하지 않는다.** 실제 플레이에서 방과 이동을 관찰한 뒤 Lua로 공간 학습을 개발한다. 병합과 탐색 방향은 [공간 학습 계획](SPACE-LEARNING.md)에 기록했다.

## 빌드와 오프라인 확인

devbox에는 Qt 6.11.3을 `.local/qt/6.11.3/gcc_64`에 설치하고 `linux-core-minimal` 프리셋으로 빌드한다. Qt Widgets와 MCP를 빼고, CP949의 Windows 매핑을 `WINDOWS-949`로 선택한다. Lua의 `setServerEncoding("CP949")`는 같은 설정의 별칭이다. `EUC-KR` 동작은 그대로다.

```bash
./play/build-headless
./build-linux-core-minimal/src/mudlet-headless --version
.local/venv/bin/python play/test_headless.py
.local/venv/bin/python play/test_party_pool.py
.local/venv/bin/python play/test_party.py
.local/venv/bin/python play/test_party_colours.py
```

셀프 테스트는 임시 프로필과 loopback 가짜 서버만 사용한다. `test_party_pool.py`는 업스트림 프로필 풀·이벤트 기능을, `test_party.py`는 실제 파티 실행기의 다섯 TCP 연결과 역할 라우팅·상태·갱신·재접속을 확인한다. 의존성 설치와 프리셋의 원본은 [업스트림 빌드 문서](../docs/platform-builds.md) 및 [CI 구성](../.github/workflows/core-mobile-build.yml)을 참조한다. 다른 Qt 설치는 `MUDLET_QT_ROOT`, 병렬 작업 수는 `JOBS`로 지정한다.

## Codex·CodeGraph

Codex에서는 `/home/dev/project/mudlet`을 프로젝트로 연다. 프로젝트의 `.codex/config.toml`이 CodeGraph를 사용하고, 로컬 인덱스는 Git에 올리지 않는다. Qt 번역 데이터와 번들된 외부 코드는 `codegraph.json`으로 제외한다.

```bash
codegraph status .
codegraph sync .
```

게임 자동화는 실제 플레이에서 필요한 것부터 Lua에 추가한다. 이 시점에는 Web·자동화 IPC·서버 MCP가 없다.
