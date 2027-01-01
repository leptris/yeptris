/* test_capabilities.cpp — the capability manifest and name lookup (#2032):
 * the manifest is strict JSON, agrees with yeptris_has_capability for every
 * capability name, and carries the library version. */

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/json.h>

namespace {

const char* const kCapabilityNames[] = {
    "json.strict",
    "json.strict.duplicate_keys",
    "json.strict.raw_tokens",
    "json.strict.nonfinite_policy",
    "json.strict.bom_policy",
    "json.strict.limits",
    "json.pull.options",
    "jsonl.reader",
    "yaml.multidoc.reader",
    "yaml.multidoc.writer",
    "yaml.multidoc.markers",
    "yaml.multidoc.tags_anchors_aliases_merge",
    "cbor.cddl",
    "cbor.canonical",
    "msgpack.canonical",
    "toml.parse",
    "query.jmespath",
    "query.jsonpath",
    "schema.2020_12",
    "schema.2020_12.streaming",
};

std::string node_str(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    return p == nullptr ? std::string() : std::string(p, len);
}

} // namespace

TEST(Capabilities, ManifestIsStrictJsonWithVersion) {
    const char* m = yeptris_capabilities_json();
    ASSERT_NE(m, nullptr);
    /* stable static storage */
    EXPECT_EQ(m, yeptris_capabilities_json());
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_parse_json(m, strlen(m), &st);
    ASSERT_NE(d, nullptr) << "manifest must be strict JSON";
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(d, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(node_str(yeptris_node_map_get(root, "library", 7)), "yeptris");
    EXPECT_EQ(node_str(yeptris_node_map_get(root, "version", 7)), yeptris_version());
    YeptrisNode caps = yeptris_node_map_get(root, "capabilities", 12);
    ASSERT_NE(caps, nullptr);
    EXPECT_EQ(yeptris_node_kind(caps), YEPTRIS_NODE_MAPPING);
    yeptris_document_free(d);
}

TEST(Capabilities, HasCapabilityAgreesWithManifest) {
    const char* m = yeptris_capabilities_json();
    ASSERT_NE(m, nullptr);
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_parse_json(m, strlen(m), &st);
    ASSERT_NE(d, nullptr);
    YeptrisNode caps = yeptris_node_map_get(yeptris_document_root(d, 0), "capabilities", 12);
    ASSERT_NE(caps, nullptr);
    EXPECT_EQ(yeptris_node_map_count(caps), sizeof(kCapabilityNames) / sizeof(kCapabilityNames[0]));
    for (const char* name : kCapabilityNames) {
        YeptrisNode v = yeptris_node_map_get(caps, name, strlen(name));
        ASSERT_NE(v, nullptr) << name;
        ASSERT_EQ(yeptris_node_tag_id(v), YEPTRIS_TAG_BOOL) << name;
        int bv = -1;
        ASSERT_EQ(yeptris_node_bool(v, &bv), YEPTRIS_OK) << name;
        EXPECT_EQ(yeptris_has_capability(name) != 0, bv != 0) << name;
    }
    yeptris_document_free(d);
    /* NULL and unknown names answer 0 */
    EXPECT_EQ(yeptris_has_capability(nullptr), 0);
    EXPECT_EQ(yeptris_has_capability(""), 0);
    EXPECT_EQ(yeptris_has_capability("no.such.capability"), 0);
    EXPECT_EQ(yeptris_has_capability("json.strict."), 0);
}

TEST(Capabilities, StrictJsonCapabilitiesArePresent) {
    EXPECT_EQ(yeptris_has_capability("json.strict"), 1);
    EXPECT_EQ(yeptris_has_capability("json.strict.duplicate_keys"), 1);
    EXPECT_EQ(yeptris_has_capability("json.strict.raw_tokens"), 1);
    EXPECT_EQ(yeptris_has_capability("json.strict.nonfinite_policy"), 1);
    EXPECT_EQ(yeptris_has_capability("json.strict.bom_policy"), 1);
    EXPECT_EQ(yeptris_has_capability("json.strict.limits"), 1);
    EXPECT_EQ(yeptris_has_capability("json.pull.options"), 1);
    EXPECT_EQ(yeptris_has_capability("query.jmespath"), 1);
    EXPECT_EQ(yeptris_has_capability("query.jsonpath"), 1);
    EXPECT_EQ(yeptris_has_capability("schema.2020_12"), 1);
    EXPECT_EQ(yeptris_has_capability("schema.2020_12.streaming"), 1);
}
