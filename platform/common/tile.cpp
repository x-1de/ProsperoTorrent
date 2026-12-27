#include "core/util.hpp"
#include "platform/platform.hpp"

namespace pt::platform {

std::string tile_param(int port) {
  // 65536 is the category of native media apps: the console lists those under Media.
  json param = {{"titleId", kTileTitleId},
                {"applicationCategoryType", 65536},
                {"deeplinkUri", "http://127.0.0.1:" + std::to_string(port) + "/"},
                {"localizedParameters", {{"defaultLanguage", "en-US"}, {"en-US", {{"titleName", "ProsperoTorrent"}}}}}};
  return param.dump(2);
}

}  // namespace pt::platform
