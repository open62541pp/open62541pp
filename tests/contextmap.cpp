#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "open62541pp/detail/contextmap.hpp"

using namespace opcua::detail;

TEST_CASE("ContextMap") {
    using Item = Staleable<int>;
    ContextMap<int, Item> map;
    auto* item = map.insert(1, std::make_unique<Item>());
    REQUIRE(map.contains(1));

    SECTION("erase") {
        CHECK(map.erase(1) == 1);
        CHECK_FALSE(map.contains(1));
    }

    SECTION("eraseStale") {
        CHECK(map.eraseStale() == 0);
        item->stale = true;
        CHECK(map.eraseStale() == 1);
        CHECK_FALSE(map.contains(1));
    }

    SECTION("erase within callback is deferred") {
        {
            const InCallbackGuard guard{item->inCallback};
            CHECK(map.erase(1) == 1);
            CHECK(map.contains(1));
            CHECK(item->stale);
            CHECK(map.eraseStale() == 0);
            map.insert(2, std::make_unique<Item>());  // calls eraseStale
            CHECK(map.contains(1));
        }
        CHECK(map.contains(1));
        CHECK(map.eraseStale() == 1);
        CHECK_FALSE(map.contains(1));
        CHECK(map.contains(2));
    }
}
