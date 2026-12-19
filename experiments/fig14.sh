#!/usr/bin/env bash
# Figure 14. Short name for fig14/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig14/run.sh" "$@"
