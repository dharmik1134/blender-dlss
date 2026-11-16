#include <cmath>

#include "COM_streaks_fade_table.hh"

namespace blender::compositor {

static double kernel_value(double t, double A, double b[], double beta[])
{
  if (t <= 0.0)
    return 1.0;
  if (t >= 1.0)
    return 0.0;
  if (A == 0.0)
    return 1.0 - t;

  double K = 0.0, value = 0.0;
  for (int i = 0; i < 3; i++) {
    double v = beta[i] * A;
    K += b[i] * (-std::expm1(-v));
    value += b[i] * std::exp(-v * t) * (-std::expm1(-v * (1.0 - t)));
  }
  return value / K;
}

static double display_value(double input, double gain)
{
  double value = -std::expm1(-gain * input);

  if (value <= 0.0031308)
    return 12.92 * value;

  return 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
}

StreaksFadeTable::StreaksFadeTable(float exposure)
{
  const int M = 2000;
  const int N = 256;
  double b[3] = {
      0.00025134892697809935,
      0.013325514282309485,
      0.9864231367907125,
  };

  double beta[3] = {
      3.419218096908084,
      17.34725732897592,
      89.40032974257707,
  };

  double previous[257];
  double gain = std::pow(2.0, exposure);

  A_table_[0] = 0.0;
  length_[0] = 0.0;
  for (int i = 0; i <= N; i++) {
    double value = 1.0 - i / double(N);
    previous[i] = display_value(value, gain);
  }

  for (int j = 1; j <= M; j++) {
    double A = std::pow(10.0, -8.0 + 9.0 * (j - 1) / (M - 1));
    A_table_[j] = A;

    double distance = 0.0;
    for (int i = 0; i <= N; i++) {
      double t = i / double(N);
      double value = kernel_value(t, A, b, beta);
      double current = display_value(value, gain);
      double difference = current - previous[i];
      distance += difference * difference;
      previous[i] = current;
    }

    length_[j] = length_[j - 1] + std::sqrt(distance);
  }
}

double StreaksFadeTable::get_A(double fade) const
{
  const int M = 2000;
  if (fade <= 0.0)
    return 0.0;
  if (fade >= 1.0)
    return 10.0;
  if (length_[M] == 0.0)
    return 0.0;

  double target = fade * length_[M];

  for (int j = 1; j <= M; j++) {
    if (length_[j] >= target && length_[j] > length_[j - 1]) {
      double t = (target - length_[j - 1]) / (length_[j] - length_[j - 1]);

      return A_table_[j - 1] + t * (A_table_[j] - A_table_[j - 1]);
    }
  }

  return 10.0;
}
StreaksFadeTable &StreaksFadeTableContainer::get(float exposure)
{
  auto &table = *map_.lookup_or_add_cb(
      exposure, [&]() { return std::make_unique<StreaksFadeTable>(exposure); });

  table.needed = true;
  return table;
}
void StreaksFadeTableContainer::reset()
{
  map_.remove_if([](auto item) { return !item.value->needed; });

  for (auto &value : map_.values()) {
    value->needed = false;
  }
}
}  // namespace blender::compositor
