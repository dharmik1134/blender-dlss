#pragma once

#include <memory>

#include "BLI_map.hh"
#include "COM_cached_resource.hh"

namespace blender::compositor {

class StreaksFadeTable : public CachedResource {
 private:
  double A_table_[2001];
  double length_[2001];

 public:
  StreaksFadeTable(float exposure);
  double get_A(double fade) const;
};

class StreaksFadeTableContainer : public CachedResourceContainer {
 private:
  Map<float, std::unique_ptr<StreaksFadeTable>> map_;

 public:
  StreaksFadeTable &get(float exposure);
  void reset() override;
};
}  // namespace blender::compositor
