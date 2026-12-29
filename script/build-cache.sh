# Source from Bash. Blood 0.0.25 refuses to store a database inside a Git checkout.
if [[ -z "${BLOODEFFECTS_CACHE:-}" ]]; then
  checkout="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
  cache_id="$(printf '%s' "$checkout" | shasum -a 256 | cut -c1-16)"
  export BLOODEFFECTS_CACHE="$HOME/Library/Caches/bloodeffects/$cache_id"
fi
mkdir -p "$BLOODEFFECTS_CACHE"
