// Web Mercator sums for the radar map; pure, for host tests.
#pragma once

#include <cmath>

namespace espn {

// The map's scale is counted in world pixels at this zoom.
static const int kMapZoom = 7;
static const int kTilePx = 256;

// Half the world's width in EPSG:3857 meters.
static const float kMercHalf = 20037508.34f;

// EPSG:3857 meters, as WMS boxes take them, in floats.
inline float merc_m_x(float lon) { return lon * kMercHalf / 180.0f; }
inline float merc_m_y(float lat) {
  const float s = sinf(lat * (float) M_PI / 180.0f);
  return 0.5f * logf((1.0f + s) / (1.0f - s)) * 6378137.0f;
}
// World pixels at zoom z, 256 a tile.
inline float merc_px_x(float lon, int z) { return (merc_m_x(lon) + kMercHalf) / (2.0f * kMercHalf) * kTilePx * (float) (1 << z); }
inline float merc_px_y(float lat, int z) { return (kMercHalf - merc_m_y(lat)) / (2.0f * kMercHalf) * kTilePx * (float) (1 << z); }
// Ground meters across one world pixel.
inline float ground_m_per_px(float lat, int z) {
  return 156543.034f * cosf(lat * (float) M_PI / 180.0f) / (float) (1 << z);
}

}  // namespace espn
