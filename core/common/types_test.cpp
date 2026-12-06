#include "doctest.h"
#include "common/types.h"

TEST_CASE("ImageView indexing") {
  uint8_t buf[4 * 3] = {};
  se::ImageView v{buf, 3, 3, 4};
  buf[2 * 4 + 1] = 7;
  CHECK(v.at(1, 2) == 7);
  CHECK(v.row(2) == buf + 8);
}
