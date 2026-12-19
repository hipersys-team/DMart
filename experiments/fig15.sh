#!/usr/bin/env bash
# Figure 15. Short name for fig15/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig15/run.sh" "$@"
