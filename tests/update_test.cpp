#include "update.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>

#define CHECK(x)                                                        \
    do {                                                                \
        if (!(x)) {                                                     \
            std::fprintf(stderr, "failed: %s line %d\n", #x, __LINE__); \
            std::exit(1);                                               \
        }                                                               \
    } while (0)

int main() {
    CHECK(parse_update("u1 2 0.5 3\nabc")->model == "abc");
    CHECK(parse_update("u1 2 0.5 0\n"));
    CHECK(!parse_update("u1 2 0.5 4\nabc"));  // truncated
    CHECK(!parse_update("u1 0 0.5 0\n"));
    CHECK(!parse_update("u1 2 1.5 0\n"));
    CHECK(!parse_update("u1 2 0.5 0 extra\n"));
    CHECK(!parse_update("hello"));

    char pattern[] = "/tmp/update_test_XXXXXX";
    CHECK(mkdtemp(pattern));
    const std::string dir = pattern;
    const auto exists = [](const std::string& path) { return std::ifstream(path).good(); };
    {
        UpdateState s(dir);
        CHECK(s.start().version == 0);
        CHECK(s.stage({1, 0.5, "model-1"}));
        CHECK(!s.stage({1, 0.5, ""}));  // seen before
        CHECK(!s.in_trial());           // not until the next start
    }
    {
        UpdateState s(dir);
        const Config c = s.start();
        CHECK(c.version == 1 && c.threshold == 0.5 && exists(c.model) && s.in_trial());
        s.commit();
        CHECK(s.current().version == 1 && !s.in_trial());
    }
    {
        UpdateState s(dir);
        CHECK(s.start().version == 1);
        CHECK(s.stage({2, 0.6, "model-2"}));
    }
    {
        UpdateState s(dir);
        CHECK(s.start().version == 2);  // then the process dies
    }
    {
        UpdateState s(dir);
        const Config c = s.start();
        CHECK(c.version == 1 && s.failed_version() == 2 && exists(c.model));
        CHECK(!exists(dir + "/v2.onnx"));
        CHECK(!s.stage({2, 0.6, ""}));  // a failed version is not retried
        CHECK(s.stage({3, 0.7, ""}));
    }
    {
        UpdateState s(dir);
        CHECK(s.start().model == dir + "/v1.onnx");  // config only: same model
        s.pause();
    }
    {
        UpdateState s(dir);
        CHECK(s.start().version == 3);  // stopped on request, so tried again
        s.roll_back();
        CHECK(s.current().version == 1 && s.failed_version() == 3 && exists(dir + "/v1.onnx"));
    }
    return 0;
}
