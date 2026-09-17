/* ============================================================================
 * ChartGeo.h  -  projection + spherical geometry for the chart
 *
 * WHY MERCATOR AND NOT A FLAT LOCAL FRAME
 * ---------------------------------------
 * A flat equirectangular frame is cheaper and, over a 2 nm view, indistinguish-
 * able. But two things break it: (1) zoom out to a 60 nm passage view at 45 deg
 * latitude and the aspect error is visible - coastlines lean; (2) NOAA ENC data
 * and every paper chart the user will cross-check against are Mercator, where a
 * constant compass course is a straight line. Rhumb-line-is-straight is the
 * entire reason Mercator exists for navigation, and it is worth one logf() per
 * projected point. Charts are the one place where "close enough" is wrong.
 *
 * The projection is spherical Mercator (sphere, not WGS-84 ellipsoid). At chart-
 * plotter zooms the ellipsoidal correction is under ~20 m worst case, well below
 * the accuracy of the ENC data itself and of a consumer GNSS fix. Using the
 * sphere keeps the inverse closed-form, which the pan/zoom code needs.
 *
 * Screen convention: x right, y DOWN (LVGL), so screen y is negated Mercator y.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include <math.h>
#include <stdint.h>

static const double GEO_R_EARTH_M = 6371000.0;    // mean radius, spherical model
static const double GEO_D2R = 0.017453292519943295;
static const double GEO_R2D = 57.29577951308232;

// Mercator saturates at the poles; clamp so a garbage fix can't produce inf.
static const double GEO_LAT_LIMIT = 85.05112878;

// ── forward / inverse Mercator (normalised: 1.0 unit == 1 radian of longitude)
inline double geoMercY(double latDeg) {
  if (latDeg >  GEO_LAT_LIMIT) latDeg =  GEO_LAT_LIMIT;
  if (latDeg < -GEO_LAT_LIMIT) latDeg = -GEO_LAT_LIMIT;
  double lat = latDeg * GEO_D2R;
  return log(tan(M_PI / 4.0 + lat / 2.0));
}
inline double geoInvMercY(double y) {
  return (2.0 * atan(exp(y)) - M_PI / 2.0) * GEO_R2D;
}

// ── the view ────────────────────────────────────────────────────────────────
// One struct describes what the chart is showing. `pxPerMerc` is pixels per
// radian of longitude at the equator; deriving everything from a single scalar
// means pan and zoom can never disagree about the aspect ratio.
struct ChartView {
  double centerLat = 0.0;
  double centerLon = 0.0;
  double pxPerMerc = 1.0e5;     // set via chartSetRangeNm()
  int    w = 800, h = 400;      // viewport size in pixels
  float  rotationRad = 0.0f;    // 0 = north-up; course-up sets this to -heading
};

// Project geographic -> screen pixels (origin at viewport top-left).
inline void geoToScreen(const ChartView& v, double latDeg, double lonDeg,
                        float& sx, float& sy) {
  double dx = (lonDeg - v.centerLon) * GEO_D2R;
  // Wrap the dateline: without this, a boat at 179.9E sees a target at 179.9W
  // fly off the far side of the screen instead of appearing 0.2 deg away.
  if (dx >  M_PI) dx -= 2.0 * M_PI;
  if (dx < -M_PI) dx += 2.0 * M_PI;
  double dy = geoMercY(latDeg) - geoMercY(v.centerLat);

  double px = dx * v.pxPerMerc;
  double py = -dy * v.pxPerMerc;        // Mercator y grows north; screen y grows down

  if (v.rotationRad != 0.0f) {          // course-up: rotate about the centre
    double c = cos(v.rotationRad), s = sin(v.rotationRad);
    double rx = px * c - py * s;
    double ry = px * s + py * c;
    px = rx; py = ry;
  }
  sx = (float)(px + v.w / 2.0);
  sy = (float)(py + v.h / 2.0);
}

// Inverse: screen pixels -> geographic. Needed by drag-to-pan and pinch-zoom,
// which must anchor on the chart position under the finger, not the centre.
inline void screenToGeo(const ChartView& v, float sx, float sy,
                        double& latDeg, double& lonDeg) {
  double px = sx - v.w / 2.0;
  double py = sy - v.h / 2.0;
  if (v.rotationRad != 0.0f) {          // undo rotation
    double c = cos(-v.rotationRad), s = sin(-v.rotationRad);
    double rx = px * c - py * s;
    double ry = px * s + py * c;
    px = rx; py = ry;
  }
  lonDeg = v.centerLon + (px / v.pxPerMerc) * GEO_R2D;
  latDeg = geoInvMercY(geoMercY(v.centerLat) - py / v.pxPerMerc);
}

// Set zoom by the range you want across the viewport WIDTH, in nautical miles.
// Mercator stretches with latitude, so the same pxPerMerc covers fewer ground
// miles the further from the equator - the cos(lat) term undoes that so "2 nm
// across" means 2 nm across in Maine and in Florida alike.
inline void chartSetRangeNm(ChartView& v, double rangeNm) {
  if (rangeNm < 0.05) rangeNm = 0.05;              // ~90 m: docking zoom floor
  if (rangeNm > 600.0) rangeNm = 600.0;
  double rangeM   = rangeNm * 1852.0;
  double lonSpan  = rangeM / (GEO_R_EARTH_M * cos(v.centerLat * GEO_D2R));  // radians
  v.pxPerMerc = v.w / lonSpan;
}

// The inverse, for the range label and the scale bar.
inline double chartRangeNm(const ChartView& v) {
  double lonSpan = v.w / v.pxPerMerc;
  return lonSpan * GEO_R_EARTH_M * cos(v.centerLat * GEO_D2R) / 1852.0;
}

// ── display scale, for SCAMIN ───────────────────────────────────────────────
// A chart scale denominator is ground distance divided by the distance the same
// span occupies on the physical screen, so it needs the panel's real pixel
// pitch - not just the zoom. The LCD-5 is a 5-inch diagonal 800x480 panel:
// sqrt(800^2+480^2) = 933 px over 5 in = 187 dpi, a pitch of 0.136 mm.
//
// >>> If you build for a panel with a different physical size, set this. Getting
//     it wrong does not break anything, it just shifts the zoom at which chart
//     detail appears and disappears.
#ifndef GEO_PX_PITCH_M
#define GEO_PX_PITCH_M 0.0001361
#endif

// Denominator of the current display scale: 40000 means 1:40000. Larger number
// = zoomed further out. Compared against each feature's SCAMIN by the renderer.
inline double chartScaleDenom(const ChartView& v) {
  double screenM = v.w * GEO_PX_PITCH_M;
  if (screenM <= 0) return 1e12;
  return (chartRangeNm(v) * 1852.0) / screenM;
}

// ── spherical distance / bearing ────────────────────────────────────────────
// Haversine rather than the law of cosines: at chart-plotter ranges (metres to
// a few miles) the cosine formula loses precision to float cancellation exactly
// where we care most - the last hundred metres to a waypoint.
inline double geoDistanceM(double lat1, double lon1, double lat2, double lon2) {
  double p1 = lat1 * GEO_D2R, p2 = lat2 * GEO_D2R;
  double dp = (lat2 - lat1) * GEO_D2R, dl = (lon2 - lon1) * GEO_D2R;
  double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
  if (a > 1.0) a = 1.0;
  return 2.0 * GEO_R_EARTH_M * asin(sqrt(a));
}

// Initial great-circle bearing, radians clockwise from true north, [0, 2pi).
inline double geoBearingRad(double lat1, double lon1, double lat2, double lon2) {
  double p1 = lat1 * GEO_D2R, p2 = lat2 * GEO_D2R, dl = (lon2 - lon1) * GEO_D2R;
  double y = sin(dl) * cos(p2);
  double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
  // Normalise with fmod, NOT "if (b < 0) b += 2pi". Due north makes atan2
  // return a tiny NEGATIVE value (-1e-16) rather than exactly zero, and the
  // naive branch turns that into 2pi - a compass reading 360 instead of 000,
  // and a value outside the [0, 2pi) range every caller is entitled to assume.
  double b = fmod(atan2(y, x) + 2.0 * M_PI, 2.0 * M_PI);
  return b < 0 ? 0.0 : b;
}

// ── local tangent-plane frame, for CPA and short-range work ─────────────────
// Metres east/north of a reference point. Valid to well under a metre over the
// tens of miles that CPA calculations span, and it turns the collision problem
// into plain 2-D vector algebra instead of spherical trigonometry.
inline void geoToLocalM(double refLat, double refLon, double lat, double lon,
                        double& east, double& north) {
  double dLon = lon - refLon;
  if (dLon >  180.0) dLon -= 360.0;
  if (dLon < -180.0) dLon += 360.0;
  east  = dLon * GEO_D2R * GEO_R_EARTH_M * cos(refLat * GEO_D2R);
  north = (lat - refLat) * GEO_D2R * GEO_R_EARTH_M;
}

// Project a position forward along a course at a speed - the dead-reckoning
// used for the COG predictor vector and for AIS target extrapolation.
inline void geoProject(double lat, double lon, double bearingRad, double distM,
                       double& outLat, double& outLon) {
  double p1 = lat * GEO_D2R, l1 = lon * GEO_D2R, d = distM / GEO_R_EARTH_M;
  double p2 = asin(sin(p1) * cos(d) + cos(p1) * sin(d) * cos(bearingRad));
  double l2 = l1 + atan2(sin(bearingRad) * sin(d) * cos(p1), cos(d) - sin(p1) * sin(p2));
  outLat = p2 * GEO_R2D;
  outLon = fmod(l2 * GEO_R2D + 540.0, 360.0) - 180.0;   // normalise to [-180, 180)
}
