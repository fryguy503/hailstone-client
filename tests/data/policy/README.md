# Client policy test vectors

Shared by the server (`tests/client_policy_test.h`, `hs::policy` in `common/hailstone/client_policy.h`) and, with
change C1, the Hailstone client's tests (its `parse_server_cfg` must read every rendering below to the values the
case sets). docs/hailstorm/hailstone-native.md section 1. A new key goes into both copies of this folder in the same
change.

Each case is `NAME.cfg` (a hailstone.cfg as an admin would write it) and `NAME.expect`:

- first, one verdict per line:
  - `ok`: valid, no warnings;
  - `error SECTION.NAME` (or `error policy` for the whole): `Validate` reports that error; the set of error lines
    is exactly the set reported;
  - `warn SECTION.NAME`: valid, with that warning; the set of warn lines is exactly the set reported;
  - `parse-error`: `ParseCfg` refuses the file (nothing is judged);
- then, for a valid case, a line `--- client` followed by `RenderForClient`'s exact bytes, to the end of the file.

`hailstone.cfg.example` is the client repository's `server/hailstone.cfg.example` (b2b4977f5): `ParseCfg` of it
round-trips through `RenderAll`.

In the Hailstone client this folder is `tests/data/policy/`, copied from Hailstorm's `tests/fixtures/policy/` (at
9b2562982) without `hailstone.cfg.example`, which is this repository's own `server/hailstone.cfg.example`. The client's
check is `tests/content_feed_test.cpp` ("server policy: Hailstorm's renderings ..."): for every valid case,
`parse_server_cfg` reads the rendering to the same rules as the `.cfg`.
