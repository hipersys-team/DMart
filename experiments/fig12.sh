#!/usr/bin/env bash
# Figure 12. Short name for fig12/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig12/run.sh" "$@"
