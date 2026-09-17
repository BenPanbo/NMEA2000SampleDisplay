/* ============================================================================
 * ChartTab.h  -  the chart plot: own ship, track, AIS, waypoint, ENC features
 *
 * RENDERING APPROACH
 * ------------------
 * Custom drawing in an LV_EVENT_DRAW_MAIN handler, NOT an lv_canvas. A canvas
 * covering this viewport would be ~640 KB of framebuffer that has to be cleared
 * and re-blitted every redraw; drawing straight into LVGL's layer means the
 * library's own dirty-area machinery clips us, nothing is double-buffered, and
 * the memory goes to the chart point pool instead. The cost is that we redraw
 * on invalidate rather than incrementally, which at 1 Hz is free.
 *
 * REDRAW RATE
 * -----------
 * The chart deliberately runs slower than the numeric tabs. Gauges update at
 * 4 Hz because a number that lags looks broken; a chart redrawn at 4 Hz just
 * burns CPU, since at 6 knots the boat moves 0.8 m between frames - less than
 * one pixel at any sane zoom. So the chart invalidates at 1 Hz, or immediately
 * when the user pans, zooms or changes orientation.
 *
 * NORTH-UP vs COURSE-UP
 * ---------------------
 * Both, toggled from the button. Course-up matches what you see over the bow
 * and is what most people want underway; north-up matches the paper chart and
 * is what you want when planning. Course-up rotates by -COG (not -heading):
 * COG is where the boat is actually going, and in any current the two differ.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "AisTargets.h"
#include "Alarms.h"
#include "ChartData.h"
#include "ChartGeo.h"
#include "ChartRaster.h"
#include "Header.h"
#include "TrackFile.h"
#include "TripStats.h"
#include "N2kState.h"
#include "Units.h"

// ── live breadcrumb (this session, RAM only) ─────────────────────────────────
// Distinct from a saved TRACK, which is a whole recorded trip on the card and
// is handled by TrackFile.h. The breadcrumb is short, volatile and always the
// current session; a track is long, on disk and explicitly chosen.
// A ring buffer of recent fixes. 600 points at one every 2 s is 20 minutes of
// history for 4.8 KB - enough to see where you have been in an anchorage or
// confirm you are holding a line, without pretending to be a passage recorder.
#define CHART_CRUMB_MAX 600
static const uint32_t CHART_CRUMB_INTERVAL_MS = 2000;
static const double   CHART_CRUMB_MIN_MOVE_M  = 5.0;   // don't log jitter at anchor

struct CrumbPoint { double lat, lon; };
inline CrumbPoint g_crumb[CHART_CRUMB_MAX];
inline uint16_t   g_crumbHead = 0, g_crumbCount = 0;
inline uint32_t   g_crumbLastMs = 0;

inline void chartCrumbAdd(double lat, double lon, uint32_t now) {
  if (isnan(lat) || isnan(lon)) return;
  if (g_crumbCount && (uint32_t)(now - g_crumbLastMs) < CHART_CRUMB_INTERVAL_MS) return;
  if (g_crumbCount) {
    const CrumbPoint& last = g_crumb[(g_crumbHead + CHART_CRUMB_MAX - 1) % CHART_CRUMB_MAX];
    if (geoDistanceM(last.lat, last.lon, lat, lon) < CHART_CRUMB_MIN_MOVE_M) return;
  }
  g_crumb[g_crumbHead] = { lat, lon };
  g_crumbHead = (uint16_t)((g_crumbHead + 1) % CHART_CRUMB_MAX);
  if (g_crumbCount < CHART_CRUMB_MAX) g_crumbCount++;
  g_crumbLastMs = now;
}
inline void chartCrumbClear() { g_crumbHead = g_crumbCount = 0; }

// ── tab state ───────────────────────────────────────────────────────────────
inline lv_obj_t*  ch_plot   = nullptr;     // the custom-drawn object
inline lv_obj_t*  ch_status = nullptr;
inline ValCard    ch_dayTime, ch_dayDist, ch_dayFuel;
inline ValCard    ch_depth, ch_sog, ch_hdg;   // live readouts overlaid on the plot
inline void (*chartOnOpenTracks)() = nullptr;   // set by the .ino
inline lv_obj_t*  ch_rangeLbl = nullptr;
inline lv_obj_t*  ch_orientLbl = nullptr;
inline ChartView  g_view;
// Three orientations, cycled by one button.
//   NORTH UP  matches the paper chart and is what you want when planning.
//   COURSE UP aligns the chart with where the boat is actually GOING (COG), so
//             in a cross-current it matches your track over the ground.
//   HEAD UP   aligns it with where the bow is POINTING (compass heading), which
//             is what you see over the foredeck. In any set and drift the two
//             differ, and which one you want depends on whether you are
//             navigating or conning - hence both.
enum ChartOrient : uint8_t { CH_NORTH_UP = 0, CH_COURSE_UP, CH_HEAD_UP, CH_ORIENT_COUNT };
inline ChartOrient g_orient = CH_NORTH_UP;

// Which base layer is drawn under the ship, track and AIS.
//   VECTOR  the baked ENC: contours and outlines, full precision at any zoom,
//           and the source the depth alarm reads.
//   RASTER  NOAA's own chart imagery: proper cartography, but north-up only and
//           no finer than about 8.5 m/pixel.
// Both overlay identically, so switching changes only the backdrop.
// What is on screen right now. Only ever these two - the mode below decides
// which, and separating the two keeps the drawing code from having to know
// anything about the handoff.
enum ChartBase : uint8_t { CH_BASE_VECTOR = 0, CH_BASE_RASTER };
inline ChartBase g_base = CH_BASE_VECTOR;

// What the user asked for, which is the thing worth remembering across boots.
//
// NOAA's tile cache stops at z14, about 3.1 nm across this plot. CH_MODE_RASTER
// stops the zoom there. CH_MODE_RASTER_AUTO instead hands the closer ranges to
// the vector chart, which has full precision at docking zoom - continuous zoom,
// no upscaling, but the chart changes appearance mid-approach. Which of those
// is right depends on the boat and the harbour, so it is a choice rather than a
// behaviour.
enum ChartMode : uint8_t {
  CH_MODE_VECTOR = 0,      // vector only
  CH_MODE_RASTER,          // NOAA only, zoom stops at the cache floor
  CH_MODE_RASTER_AUTO,     // NOAA, handing the close-in ranges to vector
  CH_MODE_COUNT
};
inline ChartMode g_baseMode = CH_MODE_VECTOR;

inline const char* ch_modeName(ChartMode m) {
  switch (m) { case CH_MODE_RASTER:      return "NOAA";
               case CH_MODE_RASTER_AUTO: return "NOAA/Vec";
               default:                  return "Vector"; }
}

// Persisted by the .ino, like every other setting here.
inline void (*chartOnModeChanged)() = nullptr;
inline lv_obj_t* ch_baseLbl = nullptr;
inline bool       g_followShip = true;     // recentre on own ship each redraw
inline float      g_rangeNm    = 2.0f;

// A snapshot the draw callback reads. The callback runs inside LVGL's render
// pass, where taking the state mutex would risk blocking the UI on the N2K
// task; so the tick copies what the chart needs into here first.
struct ChartDrawData {
  double   ownLat = NAN, ownLon = NAN;
  float    cogRad = NAN, sogMs = NAN, hdgRad = NAN;
  float    hdgTrueRad = NAN;         // heading corrected to true, NAN if unknown
  double   wpLat = NAN, wpLon = NAN;
  bool     wpValid = false;
  bool     anchorSet = false;
  double   anchorLat = NAN, anchorLon = NAN;
  float    anchorRadiusM = 0;
  AisTable ais;
  float    aisCpaLimitM = 926.0f, aisTcpaLimitS = 600.0f;
};
inline ChartDrawData g_draw;

// How many chart features survived the SCAMIN filter on the last redraw -
// shown in the status line so it is obvious whether detail is being withheld
// by zoom rather than missing from the cell.
inline uint32_t g_chartDrawn = 0;

// ── drawing helpers ─────────────────────────────────────────────────────────
inline void ch_line(lv_draw_ctx_t* ctx, lv_draw_line_dsc_t* dsc,
                    const lv_area_t* clip, float x1, float y1, float x2, float y2,
                    lv_coord_t ox, lv_coord_t oy) {
  // Cheap reject: LVGL clips properly, but feeding it thousands of far-offscreen
  // segments still costs a function call each. A chart cell can hold 60k points.
  const float MARGIN = 4000.0f;
  if ((x1 < -MARGIN && x2 < -MARGIN) || (y1 < -MARGIN && y2 < -MARGIN)) return;
  float w = (float)lv_area_get_width(clip) + MARGIN;
  float h = (float)lv_area_get_height(clip) + MARGIN;
  if ((x1 > w && x2 > w) || (y1 > h && y2 > h)) return;

  lv_point_t a = { (lv_coord_t)(x1 + ox), (lv_coord_t)(y1 + oy) };
  lv_point_t b = { (lv_coord_t)(x2 + ox), (lv_coord_t)(y2 + oy) };
  lv_draw_line(ctx, dsc, &a, &b);
}

inline void ch_dot(lv_draw_ctx_t* ctx, float x, float y, lv_coord_t ox, lv_coord_t oy,
                   int r, lv_color_t col) {
  lv_draw_rect_dsc_t d; lv_draw_rect_dsc_init(&d);
  d.bg_color = col; d.bg_opa = LV_OPA_COVER; d.radius = LV_RADIUS_CIRCLE;
  lv_area_t a = { (lv_coord_t)(x + ox - r), (lv_coord_t)(y + oy - r),
                  (lv_coord_t)(x + ox + r), (lv_coord_t)(y + oy + r) };
  lv_draw_rect(ctx, &d, &a);
}

inline void ch_circle(lv_draw_ctx_t* ctx, float x, float y, lv_coord_t ox, lv_coord_t oy,
                      int r, lv_color_t col, int width) {
  // Radius is a uint16_t in the LVGL API, so a ring whose radius has run off
  // the scale (zoomed far in with a big anchor circle) would WRAP to a small
  // one and draw a bogus circle right next to the boat. Skip instead.
  if (r <= 0 || r > 20000) return;
  lv_draw_arc_dsc_t d; lv_draw_arc_dsc_init(&d);
  d.color = col; d.width = width; d.opa = LV_OPA_60;
  lv_point_t c = { (lv_coord_t)(x + ox), (lv_coord_t)(y + oy) };
  lv_draw_arc(ctx, &d, &c, (uint16_t)r, 0, 360);
}

// Colour by feature class. Shallow water lighter, deep water darker - the
// convention on every chart ever printed, and inverting it would be actively
// dangerous for someone reading at a glance.
inline lv_color_t ch_featureColor(uint8_t type, int16_t attr) {
  switch (type) {
    case CF_LAND_AREA:     return lv_color_hex(0xC8B48C);
    case CF_COASTLINE:     return lv_color_hex(0x8A7550);
    case CF_DEPTH_AREA:
      // attr is decimetres at the shallow edge of the band.
      if (attr <= 0)    return lv_color_hex(0x6FA8C8);     // drying / intertidal
      if (attr <= 20)   return lv_color_hex(0x4E86AA);     // under 2 m
      if (attr <= 50)   return lv_color_hex(0x33627F);     // under 5 m
      if (attr <= 100)  return lv_color_hex(0x244B63);     // under 10 m
      return lv_color_hex(0x16303F);
    case CF_DEPTH_CONTOUR: return lv_color_hex(0x5C93B5);
    case CF_SOUNDING:      return lv_color_hex(0x9FC4D8);
    case CF_BUOY:          return lv_palette_main(LV_PALETTE_GREEN);
    case CF_BEACON:        return lv_palette_main(LV_PALETTE_YELLOW);
    case CF_LIGHT:         return lv_palette_main(LV_PALETTE_YELLOW);
    case CF_OBSTRUCTION:   return lv_palette_main(LV_PALETTE_RED);
    default:               return lv_palette_main(LV_PALETTE_GREY);
  }
}

// ── the draw callback ───────────────────────────────────────────────────────
inline void ch_drawEvent(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_DRAW_MAIN) return;
  lv_obj_t* obj = (lv_obj_t*)lv_event_get_target(e);
  lv_draw_ctx_t* ctx = lv_event_get_draw_ctx(e);

  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  lv_coord_t ox = area.x1, oy = area.y1;
  g_view.w = lv_area_get_width(&area);
  g_view.h = lv_area_get_height(&area);

  lv_draw_line_dsc_t ln; lv_draw_line_dsc_init(&ln);
  ln.width = 1; ln.opa = LV_OPA_COVER;

  const ChartDrawData& d = g_draw;

  // ── ENC features, painted back-to-front (the file is pre-sorted) ─────────
  // ── raster base, painted first so everything else lands on top ──────────
  if (g_base == CH_BASE_RASTER) rasterDraw(ctx, &area, g_view, lv_tick_get());

  if (g_base == CH_BASE_VECTOR && g_chartCell.loaded) {
    // SCAMIN: the chart's own producer says how far out each object should
    // remain visible. Honouring it is what keeps a harbour cell readable at
    // passage zoom instead of a solid mat of buoys and soundings, and it is
    // also the single biggest saving in draw time when zoomed out.
    const double scaleDenom = chartScaleDenom(g_view);
    uint32_t drawn = 0;
    for (uint32_t i = 0; i < g_chartCell.meta.featureCount; i++) {
      const ChartFeature& f = g_chartCell.features[i];
      if (chartFeatureTooFine(f, scaleDenom)) continue;
      drawn++;
      lv_color_t col = ch_featureColor(f.type, f.attr);

      if (f.pointCount == 1) {                       // soundings, buoys, lights
        const ChartPoint& p = g_chartCell.points[f.pointOffset];
        float sx, sy;
        geoToScreen(g_view, chartI32ToDeg(p.lat), chartI32ToDeg(p.lon), sx, sy);
        if (sx < -20 || sy < -20 || sx > g_view.w + 20 || sy > g_view.h + 20) continue;
        ch_dot(ctx, sx, sy, ox, oy, f.type == CF_SOUNDING ? 2 : 4, col);
        continue;
      }

      ln.color = col;
      ln.width = (f.type == CF_COASTLINE) ? 2 : 1;

      float px = 0, py = 0;
      for (uint16_t k = 0; k < f.pointCount; k++) {
        const ChartPoint& p = g_chartCell.points[f.pointOffset + k];
        float sx, sy;
        geoToScreen(g_view, chartI32ToDeg(p.lat), chartI32ToDeg(p.lon), sx, sy);
        if (k) ch_line(ctx, &ln, &area, px, py, sx, sy, ox, oy);
        px = sx; py = sy;
      }
      if (chartFeatureIsClosed(f) && f.pointCount > 2) {
        const ChartPoint& p0 = g_chartCell.points[f.pointOffset];
        float sx, sy;
        geoToScreen(g_view, chartI32ToDeg(p0.lat), chartI32ToDeg(p0.lon), sx, sy);
        ch_line(ctx, &ln, &area, px, py, sx, sy, ox, oy);
      }
    }
    g_chartDrawn = drawn;
  }

  // ── range rings, centred on own ship ─────────────────────────────────────
  if (!isnan(d.ownLat)) {
    float cx, cy;
    geoToScreen(g_view, d.ownLat, d.ownLon, cx, cy);
    double ringNm = chartRangeNm(g_view) / 4.0;
    double pxPerNm = (g_view.w / chartRangeNm(g_view));
    for (int r = 1; r <= 3; r++)
      ch_circle(ctx, cx, cy, ox, oy, (int)(pxPerNm * ringNm * r),
                lv_palette_darken(LV_PALETTE_GREY, 1), 1);
  }

  // ── saved tracks from previous trips ─────────────────────────────────────
  // Drawn BEFORE the live breadcrumb and in cooler colours, so where you are
  // now always reads on top of where you went last time. One colour per slot,
  // stable while a track stays loaded, so "the orange run" keeps meaning the
  // same trip as you toggle others.
  { static const lv_palette_t trkPal[TRACK_DISP_SLOTS] = {
      LV_PALETTE_TEAL, LV_PALETTE_ORANGE, LV_PALETTE_CYAN,
      LV_PALETTE_LIGHT_GREEN, LV_PALETTE_PINK, LV_PALETTE_YELLOW };
    for (int t = 0; t < TRACK_DISP_SLOTS; t++) {
      const TrackDisp& d = g_trackDisp[t];
      if (d.n < 2) continue;
      ln.color = lv_palette_darken(trkPal[t], 1);
      ln.width = 2;
      float px = 0, py = 0;
      for (uint32_t k = 0; k < d.n; k++) {
        float sx, sy;
        geoToScreen(g_view, chartI32ToDeg(d.pts[k].lat),
                            chartI32ToDeg(d.pts[k].lon), sx, sy);
        if (k) ch_line(ctx, &ln, &area, px, py, sx, sy, ox, oy);
        px = sx; py = sy;
      }
    }
  }

  // ── live breadcrumb ──────────────────────────────────────────────────────
  if (g_crumbCount > 1) {
    ln.color = lv_palette_main(LV_PALETTE_PURPLE);
    ln.width = 2;
    float px = 0, py = 0;
    for (uint16_t k = 0; k < g_crumbCount; k++) {
      uint16_t idx = (uint16_t)((g_crumbHead + CHART_CRUMB_MAX - g_crumbCount + k) % CHART_CRUMB_MAX);
      float sx, sy;
      geoToScreen(g_view, g_crumb[idx].lat, g_crumb[idx].lon, sx, sy);
      if (k) ch_line(ctx, &ln, &area, px, py, sx, sy, ox, oy);
      px = sx; py = sy;
    }
  }

  // ── anchor watch circle ──────────────────────────────────────────────────
  if (d.anchorSet && !isnan(d.anchorLat)) {
    float ax, ay;
    geoToScreen(g_view, d.anchorLat, d.anchorLon, ax, ay);
    double pxPerM = (g_view.w / (chartRangeNm(g_view) * 1852.0));
    ch_circle(ctx, ax, ay, ox, oy, (int)(pxPerM * d.anchorRadiusM),
              lv_palette_main(LV_PALETTE_ORANGE), 2);
    ch_dot(ctx, ax, ay, ox, oy, 4, lv_palette_main(LV_PALETTE_ORANGE));
  }

  // ── active waypoint and the leg to it ────────────────────────────────────
  if (d.wpValid && !isnan(d.ownLat)) {
    float wx, wy, sx, sy;
    geoToScreen(g_view, d.wpLat, d.wpLon, wx, wy);
    geoToScreen(g_view, d.ownLat, d.ownLon, sx, sy);
    ln.color = lv_palette_main(LV_PALETTE_PINK); ln.width = 2;
    ch_line(ctx, &ln, &area, sx, sy, wx, wy, ox, oy);
    ch_dot(ctx, wx, wy, ox, oy, 6, lv_palette_main(LV_PALETTE_PINK));
  }

  // ── AIS targets ──────────────────────────────────────────────────────────
  for (int i = 0; i < AIS_MAX_TARGETS; i++) {
    const AisTarget& t = d.ais.t[i];
    if (!t.used || isnan(t.lat)) continue;
    float sx, sy;
    geoToScreen(g_view, t.lat, t.lon, sx, sy);
    if (sx < -30 || sy < -30 || sx > g_view.w + 30 || sy > g_view.h + 30) continue;

    bool danger = aisIsDangerous(t, d.aisCpaLimitM, d.aisTcpaLimitS);
    lv_color_t col = danger ? lv_palette_main(LV_PALETTE_RED)
                            : lv_palette_main(LV_PALETTE_CYAN);
    ch_dot(ctx, sx, sy, ox, oy, danger ? 6 : 4, col);

    // Course vector, one minute of travel - the standard "where will it be"
    // stick. Its length encodes speed, which is why it beats an arrowhead.
    if (!isnan(t.cogRad) && !isnan(t.sogMs) && t.sogMs > 0.3f) {
      double pLat, pLon;
      geoProject(t.lat, t.lon, t.cogRad, t.sogMs * 60.0, pLat, pLon);
      float px, py;
      geoToScreen(g_view, pLat, pLon, px, py);
      ln.color = col; ln.width = danger ? 3 : 2;
      ch_line(ctx, &ln, &area, sx, sy, px, py, ox, oy);
    }

    // Label dangerous targets always, and everything else only when the view is
    // zoomed in far enough that the names will not overlap into mush. An
    // unreadable pile of overlapping labels is worse than no labels - but the
    // one target you have to talk to on the VHF must always be identifiable.
    if (danger || chartRangeNm(g_view) <= 3.0) {
      char nm[24];
      aisLabel(t, nm, sizeof nm);
      lv_draw_label_dsc_t l; lv_draw_label_dsc_init(&l);
      l.color = col;
      l.font  = &lv_font_montserrat_14;
      lv_area_t at = { (lv_coord_t)(sx + ox + 8), (lv_coord_t)(sy + oy - 7),
                       (lv_coord_t)(sx + ox + 168), (lv_coord_t)(sy + oy + 9) };
      lv_draw_label(ctx, &l, &at, nm, NULL);
    }
  }

  // ── own ship, drawn last so nothing covers it ────────────────────────────
  if (!isnan(d.ownLat)) {
    float sx, sy;
    geoToScreen(g_view, d.ownLat, d.ownLon, sx, sy);

    // COG predictor: six minutes ahead, the classic plotter default.
    if (!isnan(d.cogRad) && !isnan(d.sogMs) && d.sogMs > 0.2f) {
      double pLat, pLon;
      geoProject(d.ownLat, d.ownLon, d.cogRad, d.sogMs * 360.0, pLat, pLon);
      float px, py;
      geoToScreen(g_view, pLat, pLon, px, py);
      ln.color = lv_palette_main(LV_PALETTE_LIGHT_GREEN); ln.width = 2;
      ch_line(ctx, &ln, &area, sx, sy, px, py, ox, oy);
    }

    // Own ship: a FILLED dark hull with a bright outline, not a thin white
    // outline. White-on-white was nearly invisible over NOAA raster, which is
    // pale tan ashore and light blue afloat - the one background the original
    // colour could not survive. Filling it dark and ringing it in white works
    // on both that and the vector chart's near-black water, without depending
    // on which base layer happens to be selected.
    //
    // A triangle is convex, so lv_draw_polygon can fill it directly; the
    // convex-only limitation that rules out filled coastlines does not bite.
    float dir = !isnan(d.hdgRad) ? d.hdgRad : d.cogRad;
    if (isnan(dir)) dir = 0;
    float a = dir + g_view.rotationRad;
    const float L = 22.0f, W = 11.0f;          // was 14 x 8
    float nx = sinf(a), ny = -cosf(a);
    float tipX = sx + nx * L,        tipY = sy + ny * L;
    float lX   = sx - nx * L * 0.55f + ny * W, lY = sy - ny * L * 0.55f - nx * W;
    float rX   = sx - nx * L * 0.55f - ny * W, rY = sy - ny * L * 0.55f + nx * W;

    lv_point_t tri[3] = {
      { (lv_coord_t)(tipX + ox), (lv_coord_t)(tipY + oy) },
      { (lv_coord_t)(lX   + ox), (lv_coord_t)(lY   + oy) },
      { (lv_coord_t)(rX   + ox), (lv_coord_t)(rY   + oy) },
    };
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = lv_color_hex(0x10141A);    // near-black hull
    fill.bg_opa   = LV_OPA_COVER;
    lv_draw_polygon(ctx, &fill, tri, 3);

    ln.color = lv_color_white();
    ln.width = 3;
    ch_line(ctx, &ln, &area, tipX, tipY, lX, lY, ox, oy);
    ch_line(ctx, &ln, &area, lX, lY, rX, rY, ox, oy);
    ch_line(ctx, &ln, &area, rX, rY, tipX, tipY, ox, oy);
  } else {
    // No fix: say so in the middle of the plot rather than showing an empty
    // grid that could be mistaken for open water.
    lv_draw_label_dsc_t l; lv_draw_label_dsc_init(&l);
    l.color = lv_palette_main(LV_PALETTE_AMBER);
    l.font = &lv_font_montserrat_24;
    lv_area_t at = { (lv_coord_t)(ox + g_view.w / 2 - 120), (lv_coord_t)(oy + g_view.h / 2 - 16),
                     (lv_coord_t)(ox + g_view.w / 2 + 120), (lv_coord_t)(oy + g_view.h / 2 + 16) };
    lv_draw_label(ctx, &l, &at, "NO POSITION FIX", NULL);
  }
}

// ── controls ────────────────────────────────────────────────────────────────
inline void ch_invalidate() { if (ch_plot) lv_obj_invalidate(ch_plot); }

inline void ch_setRange(float nm) {
  if (nm < 0.1f) nm = 0.1f;
  if (nm > 200.0f) nm = 200.0f;

  // With NOAA tiles up, snap to the range that draws them exactly 1:1. Any
  // other range forces LVGL's transform path for every output pixel instead of
  // a straight blit, which is what made this tab (and touch with it) crawl.
  // The consequence is a power-of-two ladder of ranges rather than free zoom -
  // which is how every plotter behaves anyway - and a floor of about 3.1 nm.
  //
  // That floor is NOAA's, not ours: the service advertises LODs down to 0.6
  // m/pixel but its cache genuinely stops at z14 (8.55 m/pixel) and everything
  // deeper returns 404, so there is nothing finer to download. Upscaling z14
  // would put us straight back on the transform path.
  //
  // So instead of stopping the zoom button dead at the floor, hand the close-in
  // ranges to the vector chart, which has full precision at docking zoom and
  // costs nothing extra to draw. Handed back on the way out, so NOAA is still
  // what you see at every range it can actually serve.
  if (g_baseMode == CH_MODE_VECTOR) {
    g_base = CH_BASE_VECTOR;                  // free zoom, full precision
  } else {
    // Clamp to what the card can serve BEFORE snapping. Without this the zoom
    // buttons happily walk past the coarsest downloaded level and the plot goes
    // black with a perfectly plausible range label above it.
    const double widest  = rtWidestRangeNm(g_view);
    const double closest = rtClosestRangeNm(g_view);

    // Hand off only in the mode that asked for it, and only when there is a
    // cell to hand off TO - g_chartCell unloads as the boat moves. Without that
    // second test this would trade a clamped but readable chart for an empty
    // one, which is the worse failure.
    g_base = (g_baseMode == CH_MODE_RASTER_AUTO && nm < closest && g_chartCell.loaded)
               ? CH_BASE_VECTOR : CH_BASE_RASTER;

    if (g_base == CH_BASE_RASTER) {
      if (nm > widest)  nm = (float)widest;
      if (nm < closest) nm = (float)closest;
      int z = rtZoomForRange(g_view, nm);
      nm = (float)rtRangeNmForZoom(g_view, z);
    }
  }
  g_rangeNm = nm;
  chartSetRangeNm(g_view, g_rangeNm);
  if (ch_rangeLbl) lv_label_set_text_fmt(ch_rangeLbl, "%.2g nm", (double)g_rangeNm);
  ch_invalidate();
}

inline void ch_onZoomIn (lv_event_t*) { ch_setRange(g_rangeNm / 2.0f); }
inline void ch_onZoomOut(lv_event_t*) { ch_setRange(g_rangeNm * 2.0f); }
inline const char* ch_orientName(ChartOrient o) {
  switch (o) { case CH_COURSE_UP: return "Course Up";
               case CH_HEAD_UP:   return "Head Up";
               default:           return "North Up"; }
}

inline void ch_onOrient(lv_event_t*) {
  g_orient = (ChartOrient)((g_orient + 1) % CH_ORIENT_COUNT);
  if (ch_orientLbl) lv_label_set_text(ch_orientLbl, ch_orientName(g_orient));
  ch_invalidate();
}
inline void ch_onCenter(lv_event_t*) { g_followShip = true; ch_invalidate(); }

// Cycles Vector -> NOAA -> NOAA/Vec. Three positions rather than a separate
// settings row: the choice is about what you want to see on the chart, and the
// button that changes the chart is where you would look for it.
inline void ch_onBase(lv_event_t*) {
  ChartMode want = (ChartMode)((g_baseMode + 1) % CH_MODE_COUNT);

  // Only move into a raster mode if the cache actually came up; otherwise the
  // button would appear to work and the chart would go blank. Both raster modes
  // are skipped together, so the button still does something.
  if (want != CH_MODE_VECTOR) {
    rasterScanLevels();
    if (!rasterInit()) {
      Serial.println("[raster] unavailable - staying on the vector chart");
      want = CH_MODE_VECTOR;
    }
  }

  g_baseMode = want;
  if (ch_baseLbl) lv_label_set_text(ch_baseLbl, ch_modeName(g_baseMode));
  if (chartOnModeChanged) chartOnModeChanged();
  // Re-apply the range: raster snaps to its 1:1 ladder, vector does not, and
  // the handoff decision is made in there too.
  ch_setRange(g_rangeNm);
  ch_invalidate();
}
inline void ch_onTracks(lv_event_t*) { if (chartOnOpenTracks) chartOnOpenTracks(); }

// Drag to pan. Panning turns OFF ship-following - otherwise the next redraw
// would snap the view straight back and the gesture would feel broken.
inline void ch_onPress(lv_event_t* e) {
  lv_indev_t* indev = lv_indev_get_act();
  if (!indev) return;
  lv_point_t v;
  lv_indev_get_vect(indev, &v);
  if (v.x == 0 && v.y == 0) return;

  g_followShip = false;
  // Convert the pixel drag into a shift of the view centre, in the rotated
  // frame, by asking where the centre-plus-drag lands geographically.
  double lat, lon;
  screenToGeo(g_view, g_view.w / 2.0f - v.x, g_view.h / 2.0f - v.y, lat, lon);
  g_view.centerLat = lat;
  g_view.centerLon = lon;
  chartSetRangeNm(g_view, g_rangeNm);      // pxPerMerc depends on centre latitude
  ch_invalidate();
}

inline void chartTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  const int barW = 110, side = 4;
  const int plotW = hdrW() - barW - 2 * side;
  // Bottom strip carries today's totals plus the chart-status line. Sized from
  // the font rather than a magic number so it holds on the 1024x600 panel too.
  const int statH = (int)lv_font_get_line_height(&lv_font_montserrat_28) + 28;
  const int plotH = hdrContentH() - statH - 6;

  ch_plot = lv_obj_create(page);
  lv_obj_set_size(ch_plot, plotW, plotH);
  lv_obj_set_pos(ch_plot, side, 2);
  lv_obj_clear_flag(ch_plot, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(ch_plot, 0, 0);
  lv_obj_set_style_radius(ch_plot, 0, 0);
  lv_obj_set_style_bg_color(ch_plot, lv_color_hex(0x0B1B24), 0);   // deep-water blue
  lv_obj_set_style_bg_opa(ch_plot, LV_OPA_COVER, 0);
  lv_obj_add_flag(ch_plot, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(ch_plot, ch_drawEvent, LV_EVENT_DRAW_MAIN, NULL);
  lv_obj_add_event_cb(ch_plot, ch_onPress,   LV_EVENT_PRESSING,  NULL);

  g_view.w = plotW; g_view.h = plotH;

  // ── SOG / heading overlaid on the chart ─────────────────────────────────
  // On the plot rather than in the bottom strip: five cards across that strip
  // would squeeze the captions until "DISTANCE TODAY" clipped, and steering
  // numbers belong next to the picture you are steering by - which is where
  // every commercial plotter puts them. Children of ch_plot draw after its
  // DRAW_MAIN handler, so they sit on top of the chart automatically.
  // Depth leads, and gets the largest type: it is the only number here that can
  // end the day, and the same reasoning puts it top-left on the Environment tab.
  { const int chh = 72;
    ch_depth = hdrCard(ch_plot, "Depth", 8, 8, 140, chh, &lv_font_montserrat_38);

    // Fully opaque, with an explicit dark background rather than the theme's.
    // A translucent panel is fine over the vector chart's dark water and
    // illegible over NOAA raster, which is pale tan on land and carries its own
    // text and symbols - exactly where a depth reading must not become hard to
    // read. The chart it covers is the top-left corner, away from own ship.
    for (ValCard* c : { &ch_depth }) {
      if (!c->box) continue;
      lv_obj_set_style_bg_color(c->box, lv_color_hex(0x0C141B), 0);
      lv_obj_set_style_bg_opa(c->box, LV_OPA_COVER, 0);
      lv_obj_set_style_border_color(c->box, lv_palette_darken(LV_PALETTE_GREY, 2), 0);
      lv_obj_set_style_border_opa(c->box, LV_OPA_COVER, 0);
    } }

  // control column on the right
  int bx = side + plotW + 4, by = 4;
  auto mkBtn = [&](const char* txt, lv_event_cb_t cb, int h) -> lv_obj_t* {
    lv_obj_t* b = lv_btn_create(page);                 // >>> v9: lv_button_create
    lv_obj_set_size(b, barW - 8, h);
    lv_obj_set_pos(b, bx, by);
    by += h + 5;
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, txt); lv_obj_center(l);
    return l;
  };
  mkBtn(LV_SYMBOL_PLUS,  ch_onZoomIn,  44);
  mkBtn(LV_SYMBOL_MINUS, ch_onZoomOut, 44);

  ch_rangeLbl = lv_label_create(page);
  lv_obj_set_style_text_font(ch_rangeLbl, &lv_font_montserrat_20, 0);
  lv_obj_set_pos(ch_rangeLbl, bx + 8, by);
  lv_label_set_text(ch_rangeLbl, "2 nm");
  by += 28;

  ch_orientLbl = mkBtn(ch_orientName(g_orient), ch_onOrient, 42);
  mkBtn("Centre", ch_onCenter, 42);
  ch_baseLbl = mkBtn(ch_modeName(g_baseMode), ch_onBase, 42);
  mkBtn("Tracks", ch_onTracks, 42);

  // ── today's totals ───────────────────────────────────────────────────────
  // On the chart rather than a tab of their own: "how far, how long, how much
  // fuel" is the question you ask while looking at where you have been.
  // Five cards now: the two live steering numbers get the wider slots and the
  // three running totals are narrowed, since they are reference figures rather
  // than something you steer by. Widths are derived so the captions still fit
  // at 14 pt: "DISTANCE TODAY" needs about 100 px of the 60% the caption gets.
  { int y = 2 + plotH + 4;
    const int gap = 6;
    const int liveW = 106;
    const int dayW  = (plotW - 2 * liveW - 4 * gap) / 3;
    int x = side;
    ch_sog     = hdrCard(page, "SOG",       x, y, liveW, statH, &lv_font_montserrat_28); x += liveW + gap;
    ch_hdg     = hdrCard(page, "Heading",   x, y, liveW, statH, &lv_font_montserrat_28); x += liveW + gap;
    ch_dayTime = hdrCard(page, "Time Today", x, y, dayW, statH, &lv_font_montserrat_28); x += dayW + gap;
    ch_dayDist = hdrCard(page, "Distance Today", x, y, dayW, statH, &lv_font_montserrat_28); x += dayW + gap;
    ch_dayFuel = hdrCard(page, "Fuel Today", x, y, dayW, statH, &lv_font_montserrat_28); }

  ch_status = lv_label_create(page);
  lv_obj_set_style_text_font(ch_status, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(ch_status, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_obj_set_width(ch_status, barW - 8);
  lv_label_set_long_mode(ch_status, LV_LABEL_LONG_WRAP);
  lv_obj_set_pos(ch_status, side + plotW + 8, 2 + plotH + 4);
  lv_label_set_text(ch_status, g_chartStatus);

  chartSetRangeNm(g_view, g_rangeNm);
}

// Called from the UI tick. Copies what the draw callback needs (it cannot take
// the state lock itself - see ChartDrawData) and requests a redraw at 1 Hz.
inline void chartTabUpdate(const N2kState& s, const AisTable& ais, const AlarmSet& alm,
                           const DayStats& day, const UnitPrefs& u,
                           uint32_t now, bool visible) {
  if (!ch_plot) return;

  double lat = s.nav.lat.get(now, TTL_FAST);
  double lon = s.nav.lon.get(now, TTL_FAST);

  // Swap to the right cell as the boat moves, including the first time a fix
  // arrives after boot. Rate-limited internally.
  chartAutoReload(lat, lon, now);

  // The track keeps building whether or not the chart tab is on screen -
  // otherwise switching to the chart after an hour would show no history.
  chartCrumbAdd(lat, lon, now);

  if (!visible) return;

  // ── today's totals ───────────────────────────────────────────────────────
  // Once a second, not every tick. These are slow-moving numbers, and with
  // full-refresh rendering each label write repaints the entire panel - so
  // updating them at 4 Hz forced the chart to redraw at 4 Hz too, four times
  // more often than it asked for.
  static uint32_t lastStats = 0;
  if ((uint32_t)(now - lastStats) >= 1000) { lastStats = now;

    // SOG and heading update at 1 Hz here, not at the 4 Hz tick rate. Under
    // full-refresh rendering each label write repaints the whole panel, so
    // updating these faster would drag the chart's redraw up with them - the
    // exact thing that made the tile mosaic visibly pulse. The Navigation tab
    // carries the same two numbers at 4 Hz when you want them lively.
    // Depth, with the same shallow/critical colouring the Environment tab uses,
    // driven by the same alarm threshold so the two can never disagree.
    { float dM = envDepthCorrected(s.env, now);
      float lim = alm.cfg[ALM_SHALLOW].threshold;
      hdrSetWarn(ch_depth, "%.1f", uDepth(dM, u.depth),
                 !isnan(dM) && dM < lim * 2.0f,
                 !isnan(dM) && dM < lim);
      hdrSetUnit(ch_depth, uDepthLbl(u.depth)); }

    hdrSet(ch_sog, "%.1f", uSpeed(s.nav.sogMs.get(now, TTL_FAST), u.speed));
    hdrSetUnit(ch_sog, uSpeedLbl(u.speed));

    { float hdg = s.nav.headingRad.get(now, TTL_FAST);
      hdrSet(ch_hdg, "%03.0f", isnan(hdg) ? NAN : uDeg(uNorm2Pi(hdg)));
      // The reference is part of the reading: 258 magnetic and 258 true are six
      // degrees apart here, and more than fifteen in New England.
      hdrSetUnit(ch_hdg, isnan(hdg) ? "\xC2\xB0"
                       : (s.nav.headingIsTrue ? "\xC2\xB0T" : "\xC2\xB0M")); }

    char b[16];
    uFmtHM((float)day.underwaySec, b, sizeof b);
    hdrSetText(ch_dayTime, b);
    hdrSetUnit(ch_dayTime, "h:mm");

    { float dv = uDist((float)day.distanceM, u.dist);
      hdrSet(ch_dayDist, uDistFmt(dv), dv); }   // 2 decimals until 100
    hdrSetUnit(ch_dayDist, uDistLbl(u.dist));

    // Fuel shows "--" until a rate has actually been seen, rather than a
    // confident 0.0 that could equally mean "no fuel sender on this bus".
    bool anyFuel = day.fuelL > 0.0001;
    hdrSet(ch_dayFuel, "%.1f", anyFuel ? uVol((float)day.fuelL, u.vol) : NAN);
    hdrSetUnit(ch_dayFuel, uVolLbl(u.vol)); }

  g_draw.ownLat = lat; g_draw.ownLon = lon;
  g_draw.cogRad = s.nav.cogRad.get(now, TTL_FAST);
  g_draw.sogMs  = s.nav.sogMs.get(now, TTL_FAST);
  g_draw.hdgRad     = s.nav.headingRad.get(now, TTL_FAST);
  g_draw.hdgTrueRad = navTrueHeading(s.nav, now);

  double wLat = s.nav.wpLat.get(now, TTL_NORMAL), wLon = s.nav.wpLon.get(now, TTL_NORMAL);
  g_draw.wpValid = !isnan(wLat) && !isnan(wLon);
  g_draw.wpLat = wLat; g_draw.wpLon = wLon;

  g_draw.anchorSet     = alm.anchorSet;
  g_draw.anchorLat     = alm.anchorLat;
  g_draw.anchorLon     = alm.anchorLon;
  g_draw.anchorRadiusM = alm.cfg[ALM_ANCHOR].threshold;
  g_draw.aisCpaLimitM  = alm.aisCpaLimitM;
  g_draw.aisTcpaLimitS = alm.aisTcpaLimitS;
  g_draw.ais = ais;

  if (g_followShip && !isnan(lat)) {
    g_view.centerLat = lat;
    g_view.centerLon = lon;
    chartSetRangeNm(g_view, g_rangeNm);
  }
  // Apply the chosen orientation. If the datum it needs is missing the view
  // falls back to north-up rather than freezing at the last rotation, which
  // would leave the chart silently misaligned with no indication.
  {
    float rot = 0.0f;
    if (g_orient == CH_COURSE_UP && !isnan(g_draw.cogRad)) {
      rot = -g_draw.cogRad;
    } else if (g_orient == CH_HEAD_UP) {
      // Prefer TRUE heading: the chart is true-north referenced, so rotating by
      // a magnetic heading tilts it by the local variation (about 6 degrees in
      // Florida, over 15 in parts of New England). Fall back to the raw compass
      // heading only when variation is unknown - a few degrees out still beats
      // a Head Up button that does nothing.
      if (!isnan(g_draw.hdgTrueRad))   rot = -g_draw.hdgTrueRad;
      else if (!isnan(g_draw.hdgRad))  rot = -g_draw.hdgRad;
    }
    g_view.rotationRad = rot;
  }

  if (ch_status) {
    static char sb[96];
    if (!g_chartCell.loaded)
      snprintf(sb, sizeof(sb), "%s\nplot only", g_chartStatus);
    else if (!isnan(lat) && !chartCellCovers(lat, lon))
      snprintf(sb, sizeof(sb), "%s\nOUTSIDE this cell", g_chartCell.name);
    else
      snprintf(sb, sizeof(sb), "%s", g_chartStatus);
    if (g_base == CH_BASE_RASTER) {
      rasterRescanIfEmpty(now);      // a re-inserted card recovers on its own
      char rb[64]; rasterStatus(rb, sizeof rb);
      snprintf(sb, sizeof(sb), "NOAA\n%s", rb);
    }
    { int tn = trackDisplayCount();
      if (tn) {
        size_t n = strlen(sb);
        snprintf(sb + n, sizeof(sb) - n, "\n%d track%s shown", tn, tn == 1 ? "" : "s");
      } }
    lv_label_set_text(ch_status, sb);
  }

  // 1 Hz redraw - see the header comment on why this is deliberately slower
  // than the numeric tabs.
  static uint32_t lastDraw = 0;
  if ((uint32_t)(now - lastDraw) >= 1000) { lastDraw = now; ch_invalidate(); }
}
