#!/usr/bin/env bash
# Figure 13. Short name for fig13/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig13/run.sh" "$@"
