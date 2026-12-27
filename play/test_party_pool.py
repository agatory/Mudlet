"""Verify the upstream profile pool and event routing without connecting to any game."""

from subprocess import run
from tempfile import TemporaryDirectory

from test_headless import BINARY


FOLLOWERS = ("deal", "heal1", "heal2", "heal3")

FOLLOWER_SCRIPT = """
registerAnonymousEventHandler("partyProbeState", function(_, hp, origin)
  assert(origin == "tank")
  raiseGlobalEvent("partyProbeAck", hp)
end)
registerAnonymousEventHandler("partyProbeCommand", function(_, role, cmd, origin)
  if role == getProfileName() then
    assert(origin == "tank" and cmd == "loopback-probe")
    raiseGlobalEvent("partyProbeSent", cmd)
  end
end)
"""

TANK_PROBE = r"""
local followers = {"deal", "heal1", "heal2", "heal3"}
for _, role in ipairs(followers) do
  assert(loadProfile(role, true))
end
local seen, selected, senderReceived = {}, {}, false
registerAnonymousEventHandler("partyProbeState", function() senderReceived = true end)
registerAnonymousEventHandler("partyProbeAck", function(_, hp, origin)
  assert(hp == 72 and not seen[origin])
  seen[origin] = true
end)
registerAnonymousEventHandler("partyProbeSent", function(_, cmd, origin)
  assert(cmd == "loopback-probe")
  selected[#selected + 1] = origin
end)
raiseGlobalEvent("partyProbeState", 72)
for _, role in ipairs(followers) do
  assert(seen[role], role .. " missed the state")
end
assert(not senderReceived)
raiseGlobalEvent("partyProbeCommand", "heal2", "loopback-probe")
assert(#selected == 1 and selected[1] == "heal2")
echo("FIVE_PROFILE_PROBE_OK\n")
"""


def verify():
    with TemporaryDirectory() as work:
        base = [str(BINARY), "--config-dir", work, "--offline", "--no-stdin",
                "--host", "127.0.0.1", "--port", "9"]

        def execute(role, code):
            result = run([*base, "-p", role, "-e", code, "-e", "closeMudlet()"],
                         capture_output=True, timeout=15, cwd=work)
            assert result.returncode == 0, (role, result.stderr[-2200:])
            return result.stderr

        for role in FOLLOWERS:
            execute(role, 'assert(permScript("party-probe", "", '
                          f'[=[{FOLLOWER_SCRIPT}]=])); assert(enableScript("party-probe"))')
        result = execute("tank", TANK_PROBE)
        assert b"FIVE_PROFILE_PROBE_OK" in result, result[-2200:]
    print("Single Mudlet process: five offline profiles, shared event, and exact target OK")


if __name__ == "__main__":
    verify()
