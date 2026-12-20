#!/bin/zsh
# Double-click to start the Qualia coach (keep this window open while you use it in Logic).
cd "${0:A:h}"
exec python3 agent_server.py
