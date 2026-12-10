# Slice: sdk-sample-tools-test

## Summary

Self-tests for the Gate B evidence-chain tools `tools/sdk_sample_bridge.py`
and `tools/package_sdk_sample.py` (the bridge's str-into-binary-socket bug
caused the callee crash on 2026-12-09). The tests pin byte-verbatim
forwarding, summary/`relayed` verdict parsing, bundle manifest hashes and
refusal of existing output / missing runtime files.

## Scope

- `tools/test_sdk_sample_tools.py`
- `tools/sdk_sample_bridge.py`
- `tools/package_sdk_sample.py`

## Verification

`python tools/test_sdk_sample_tools.py` exits 0 (also wired into CI).
