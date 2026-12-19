#!/usr/bin/env bash
# Figures 10 and 20. Short name for fig10/run.sh; every option passes through.
exec "$(cd "$(dirname "$0")" && pwd)/fig10/run.sh" "$@"
