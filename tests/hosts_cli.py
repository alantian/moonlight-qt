"""Offline host listing with an isolated portable settings directory."""

import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

binary = Path(sys.argv[1]).resolve(strict=True)
with TemporaryDirectory() as home:
    settings = Path(home, "Moonlight Game Streaming Project", "Moonlight.ini")
    settings.parent.mkdir()
    Path(home, "portable.dat").touch()

    def check(*expected):
        result = subprocess.run([binary, "hosts"], cwd=home, timeout=20, check=True,
                                text=True, capture_output=True,
                                env={**os.environ, "QT_QPA_PLATFORM": "offscreen", "HOME": home})
        assert result.stdout.splitlines() == list(expected), result.stdout

    # Conflicting formats fail before discovery and leave stdout clean.
    conflict = subprocess.run([binary, "list", "--verbose", "--json", "--csv", "example.invalid"],
                              cwd=home, timeout=20, text=True, capture_output=True,
                              env={**os.environ, "QT_QPA_PLATFORM": "offscreen", "HOME": home})
    assert conflict.returncode != 0 and not conflict.stdout, conflict
    assert "--csv and --json cannot be combined" in conflict.stderr, conflict.stderr

    check()
    settings.write_text(r"""[hosts]
size=3
1\uuid=first
1\localaddress=192.0.2.1
1\remoteaddress=203.0.113.2
2\uuid=second
2\manualaddress=2001:db8::1
2\manualport=48001
3\uuid=third
3\serverid=ca-demo
3\manualaddress=example.org
3\localaddress=192.0.2.3
""")
    check("192.0.2.1", "[2001:db8::1]:48001", "example.org")
    with settings.open("a") as f:
        f.write(r"""
[hostsbackup]
size=1
1\uuid=backup
1\manualaddress=192.0.2.4
1\manualport=48002
""")
    check("192.0.2.4:48002")
    assert "ca-demo" in settings.read_text()
