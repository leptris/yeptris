#!/usr/bin/env bash
# fetch-corpora.sh — pinned conformance corpora (TODO.impl/16, 08C).
#
# The corpora are fetched at pinned revisions into test/conformance/data/
# (gitignored). Reproducible: the pins live here.
set -euo pipefail
cd "$(dirname "$0")/.."

DATA=test/conformance/data
YTS_PIN=da267a5c4782e7361e82889e76c0dc7df0e1e870 # yaml-test-suite
JTS_PIN=1ef36fa01286573e846ac449e8683f8833c5b26a # JSONTestSuite (nst)
JPT_PIN=2a928f9044aad35c74e2788d498bcf2c6b91adea # json-patch-tests (RFC 6902 vectors, #1946)
JMT_PIN=53abcc37901891cf4308fcd910eab287416c4609 # jmespath.test (JMESPath compliance suite, #1945)
TT_PIN=96fd088448ec0f4d9f061c730ed7854399c46faf # toml-test (TOML 1.0.0 vectors, #1950)
JCT_PIN=9c3681e0822c4ac3c806c5c9b07c3737bc7d82be # jsonpath-compliance-test-suite (RFC 9535 CTS, #1978)
J5T_PIN=ceb24d4080137d70833f86c25659c1331b80a387 # json5-tests (JSON5 1.0 vectors, #2000)
JSN_PIN=3f05891cac5d51ffa068d7076d1372130e00c829 # JSON-Schema-Test-Suite (draft2020-12, #1996)

mkdir -p "$DATA"

if [ ! -d "$DATA/yaml-test-suite" ]; then
    git -c core.autocrlf=false clone -q https://github.com/yaml/yaml-test-suite.git "$DATA/yaml-test-suite"
    git -C "$DATA/yaml-test-suite" checkout -q "$YTS_PIN"
    echo "corpora: fetched yaml-test-suite at $YTS_PIN"
else
    echo "corpora: $DATA/yaml-test-suite already present"
fi

if [ ! -d "$DATA/json-test-suite" ]; then
    git -c core.autocrlf=false clone -q https://github.com/nst/JSONTestSuite.git "$DATA/json-test-suite"
    git -C "$DATA/json-test-suite" checkout -q "$JTS_PIN"
    echo "corpora: fetched JSONTestSuite at $JTS_PIN"
else
    echo "corpora: $DATA/json-test-suite already present"
fi

if [ ! -d "$DATA/json-patch-tests" ]; then
    git -c core.autocrlf=false clone -q https://github.com/json-patch/json-patch-tests.git "$DATA/json-patch-tests"
    git -C "$DATA/json-patch-tests" checkout -q "$JPT_PIN"
    echo "corpora: fetched json-patch-tests at $JPT_PIN"
else
    echo "corpora: $DATA/json-patch-tests already present"
fi

if [ ! -d "$DATA/jmespath-test" ]; then
    git -c core.autocrlf=false clone -q https://github.com/jmespath/jmespath.test.git "$DATA/jmespath-test"
    git -C "$DATA/jmespath-test" checkout -q "$JMT_PIN"
    echo "corpora: fetched jmespath-test at $JMT_PIN"
else
    echo "corpora: $DATA/jmespath-test already present"
fi
if [ ! -d "$DATA/toml-test" ]; then
    git -c core.autocrlf=false clone -q https://github.com/BurntSushi/toml-test.git "$DATA/toml-test"
    git -C "$DATA/toml-test" checkout -q "$TT_PIN"
    echo "corpora: fetched toml-test at $TT_PIN"
else
    echo "corpora: $DATA/toml-test already present"
fi


if [ ! -d "$DATA/jsonpath-compliance-test-suite" ]; then
    git -c core.autocrlf=false clone -q https://github.com/jsonpath-standard/jsonpath-compliance-test-suite.git "$DATA/jsonpath-compliance-test-suite"
    git -C "$DATA/jsonpath-compliance-test-suite" checkout -q "$JCT_PIN"
    echo "corpora: fetched jsonpath-compliance-test-suite at $JCT_PIN"
else
    echo "corpora: $DATA/jsonpath-compliance-test-suite already present"
fi

if [ ! -d "$DATA/json5-tests" ]; then
    git -c core.autocrlf=false clone -q https://github.com/json5/json5-tests.git "$DATA/json5-tests"
    git -C "$DATA/json5-tests" checkout -q "$J5T_PIN"
    echo "corpora: fetched json5-tests at $J5T_PIN"
else
    echo "corpora: $DATA/json5-tests already present"
fi

# JSON-Schema-Test-Suite (#1996): the draft2020-12 tree carries the
# mandatory validation tests, optional/format (format assertions), the
# optional format-assertion vocabulary cases, and the remotes/ fixture
# documents the reference cases resolve against. Pinned before the
# upstream repository's 2026-11-03 "unify" restructure, the layout the
# vendored fixtures under test/conformance/jsonschema/tests come from.
if [ ! -d "$DATA/json-schema-test-suite" ]; then
    git -c core.autocrlf=false clone -q https://github.com/json-schema-org/JSON-Schema-Test-Suite.git "$DATA/json-schema-test-suite"
    git -C "$DATA/json-schema-test-suite" checkout -q "$JSN_PIN"
    echo "corpora: fetched JSON-Schema-Test-Suite at $JSN_PIN"
else
    echo "corpora: $DATA/json-schema-test-suite already present"
fi
