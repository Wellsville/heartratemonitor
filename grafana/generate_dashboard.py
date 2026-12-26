#!/usr/bin/env python3
# Generates grafana/heartrate-dashboard.json. Edit this, not the JSON:
#   python3 grafana/generate_dashboard.py grafana/heartrate-dashboard.json
import json, sys

DS = {"type": "influxdb", "uid": "${ds}"}

def flux(metric, rng=None, agg=True, fn="mean", last=False, fill="null"):
    # InfluxQL. HA stores each entity in a measurement named after its unit
    # (or entity id), tagged entity_id, field "value": search all measurements.
    sel = 'last("value")' if rng else f'{fn}("value")'
    where = f'"entity_id" =~ /^heart_rate_monitor_[0-9]+_{metric}$/ AND '
    where += f"time > now() - {rng}" if rng else "$timeFilter"
    group = 'GROUP BY "entity_id"' if (rng or not agg) else f'GROUP BY time($__interval), "entity_id" fill({fill})'
    if not agg and not rng: sel = '"value"'
    return f'SELECT {sel} FROM /.*/ WHERE {where} {group}'

def target(q, ref="A", alias="$tag_entity_id"):
    return {"refId": ref, "datasource": DS, "query": q, "rawQuery": True,
            "resultFormat": "time_series", "alias": alias}

# Room reaction: how many viewers have a reaction score >= ROOM_THRESHOLD in
# the same bucket (each viewer's max in the bucket). Several at once points to
# something in the game; one alone may just be someone getting up.
ROOM_THRESHOLD = 50
def room_query():
    inner = ('SELECT max("value") AS "m" FROM /.*/ WHERE "entity_id" =~ /^heart_rate_monitor_[0-9]+_reaction$/ '
             'AND $timeFilter GROUP BY time($__interval), "entity_id"')
    return (f'SELECT count("m") FROM ({inner}) WHERE "m" >= {ROOM_THRESHOLD} AND $timeFilter '
            'GROUP BY time($__interval) fill(0)')

RENAME = [
  {"id": "renameByRegex", "options": {"regex": "heart_rate_monitor_([0-9]+)_hrv_baseline", "renamePattern": "Viewer $1 baseline"}},
  {"id": "renameByRegex", "options": {"regex": "heart_rate_monitor_([0-9]+)_.*", "renamePattern": "Viewer $1"}},
]

# Viewer names come from each device's "Viewer" sensor (set on the device's
# web page). Series are first renamed "Viewer N" (transform), then given the
# name; if the lookup fails the label stays "Viewer N".
MAX_DEVICES = 8
NAME_OVERRIDES = []
for n in range(1, MAX_DEVICES + 1):
    NAME_OVERRIDES += [
      {"matcher": {"id": "byName", "options": f"Viewer {n}"},
       "properties": [{"id": "displayName", "value": f"${{name{n}}}"}]},
      {"matcher": {"id": "byName", "options": f"Viewer {n} baseline"},
       "properties": [{"id": "displayName", "value": f"${{name{n}}} baseline"}]},
    ]
NAME_VARS = [
  {"name": f"name{n}", "type": "query", "datasource": DS, "hide": 2, "refresh": 2,
   "query": 'SELECT last("state") FROM /.*/ WHERE "entity_id" = ' + f"'heart_rate_monitor_{n}_viewer'",
   "current": {}, "includeAll": False, "multi": False}
  for n in range(1, MAX_DEVICES + 1)]

pid = [0]
def panel(kind, title, x, y, w, h, targets, unit=None, mn=None, mx=None, thresholds=None,
          decimals=None, options=None, custom=None, overrides=None, desc=None, interval=None):
    pid[0] += 1
    # Shown when a viewer's sensor is off or the signal is poor.
    defaults = {"noValue": "–"}
    if unit: defaults["unit"] = unit
    if mn is not None: defaults["min"] = mn
    if mx is not None: defaults["max"] = mx
    if decimals is not None: defaults["decimals"] = decimals
    defaults["thresholds"] = {"mode": "absolute", "steps": thresholds or [{"color": "blue", "value": None}]}
    defaults["color"] = {"mode": "thresholds"} if thresholds else {"mode": "palette-classic"}
    if custom: defaults["custom"] = custom
    p = {"id": pid[0], "type": kind, "title": title, "datasource": DS,
         "gridPos": {"x": x, "y": y, "w": w, "h": h},
         "targets": targets,
         "fieldConfig": {"defaults": defaults, "overrides": (overrides or []) + NAME_OVERRIDES},
         "options": options or {}, "transformations": RENAME}
    if desc: p["description"] = desc
    # Minimum GROUP BY bucket: no finer than the device publishes, or most
    # buckets are empty and the line breaks into invisible dots.
    if interval: p["interval"] = interval
    return p

STRESS_STEPS = [{"color": "green", "value": None}, {"color": "yellow", "value": 30},
                {"color": "orange", "value": 50}, {"color": "red", "value": 70}]
HR_STEPS = [{"color": "green", "value": None}, {"color": "yellow", "value": 100},
            {"color": "red", "value": 130}]

stat_opts = {"reduceOptions": {"calcs": ["lastNotNull"], "fields": "", "values": False},
             "colorMode": "value", "graphMode": "area", "textMode": "value_and_name",
             "justifyMode": "auto", "orientation": "auto"}
gauge_opts = {"reduceOptions": {"calcs": ["lastNotNull"], "fields": "", "values": False},
              "showThresholdMarkers": True, "showThresholdLabels": False}

line = lambda **kw: {"drawStyle": "line", "lineWidth": 2, "fillOpacity": 0, "spanNulls": False,
                     "showPoints": "never", "lineInterpolation": "smooth", **kw}

panels = [
  # Current values. Short ranges so a viewer whose sensor is off shows "No data", not a stale value.
  panel("stat", "Heart rate now", 0, 0, 8, 6,
        [target(flux("heart_rate", "1m"))],
        unit="bpm", decimals=0, thresholds=HR_STEPS, options=stat_opts,
        desc="Last minute. Empty when the sensor is off or the signal is poor."),
  panel("gauge", "Stress now", 8, 0, 8, 6,
        [target(flux("stress", "1m"))],
        unit="none", mn=0, mx=100, decimals=0, thresholds=STRESS_STEPS, options=gauge_opts,
        desc="0-100: drop in HRV below each viewer's own baseline. Empty while calibrating."),
  panel("stat", "HRV now (RMSSD)", 16, 0, 8, 6,
        [target(flux("hrv_rmssd", "1m"))],
        unit="ms", decimals=1, options={**stat_opts, "colorMode": "none"}),

  panel("timeseries", "Heart rate", 0, 6, 24, 9,
        [target(flux("heart_rate"))], unit="bpm", decimals=0,
        custom=line(spanNulls=3000), interval="2s",
        options={"legend": {"displayMode": "table", "placement": "right",
                     "calcs": ["lastNotNull", "min", "mean", "max"]},
                     "tooltip": {"mode": "multi", "sort": "desc"}}),
  panel("timeseries", "Reaction", 0, 15, 24, 8,
        [target(flux("reaction", fn="mean"))], unit="none", mn=0, mx=100, decimals=0,
        thresholds=STRESS_STEPS,
        custom=line(thresholdsStyle={"mode": "area"}, fillOpacity=0, spanNulls=25000), interval="10s",
        overrides=[{"matcher": {"id": "byType", "options": "number"},
                    "properties": [{"id": "color", "value": {"mode": "palette-classic"}}]}],
        options={"legend": {"displayMode": "table", "placement": "right",
                 "calcs": ["lastNotNull", "mean", "max"]},
                 "tooltip": {"mode": "multi", "sort": "desc"}},
        desc="0-100: heart rate above each viewer's own median of the last 20 min (+20 bpm = 100). "
             "Shows moments; slow drift over the evening cancels out."),
  panel("timeseries", "Room reaction", 0, 23, 24, 6,
        [target(room_query(), alias="Viewers reacting")], unit="none", mn=0, decimals=0,
        thresholds=[{"color": "transparent", "value": None}, {"color": "yellow", "value": 1},
                    {"color": "orange", "value": 2}, {"color": "red", "value": 3}],
        custom={"drawStyle": "bars", "fillOpacity": 80, "lineWidth": 1, "gradientMode": "scheme",
                "barAlignment": 0, "showPoints": "never", "axisSoftMax": 3},
        interval="1m",
        options={"legend": {"showLegend": False}, "tooltip": {"mode": "single"}},
        desc=f"Number of viewers with a reaction score of {ROOM_THRESHOLD} or more in the same minute. "
             "2 or more at once usually means something happened in the game; one alone may be "
             "someone getting up. On Dec 13 this flagged a GB touchdown, the Bills TD before half, "
             "halftime and a big play with no score marker."),
  panel("state-timeline", "Moving", 0, 29, 24, 5,
        [target(flux("moving", fn="max", fill="null"))], interval="10s",
        thresholds=[{"color": "transparent", "value": None}, {"color": "orange", "value": 0.5}],
        options={"showValue": "never", "mergeValues": True, "rowHeight": 0.8,
                 "legend": {"showLegend": False}},
        overrides=[{"matcher": {"id": "byType", "options": "number"},
                    "properties": [{"id": "mappings", "value": [
                        {"type": "range", "options": {"from": 0.5, "to": 1, "result": {"text": "Moving"}}},
                        {"type": "range", "options": {"from": 0, "to": 0.4999, "result": {"text": "Still"}}}]}]}],
        desc="Orange = the viewer's hand moved (accelerometer, boards that have one). A reaction "
             "peak while moving is likely standing up or walking, not the game."),
  panel("timeseries", "Stress", 0, 34, 24, 8,
        [target(flux("stress", fn="mean"))], unit="none", mn=0, mx=100, decimals=0,
        thresholds=STRESS_STEPS,
        custom=line(thresholdsStyle={"mode": "area"}, fillOpacity=0, spanNulls=25000), interval="10s",
        overrides=[{"matcher": {"id": "byType", "options": "number"},
                    "properties": [{"id": "color", "value": {"mode": "palette-classic"}}]}],
        options={"legend": {"displayMode": "table", "placement": "right",
                 "calcs": ["lastNotNull", "mean", "max"]},
                 "tooltip": {"mode": "multi", "sort": "desc"}}),
  panel("timeseries", "HRV (RMSSD) and baseline", 0, 42, 16, 8,
        [target(flux("hrv_rmssd"), "A"),
         target(flux("hrv_baseline", agg=False), "B")],
        unit="ms", decimals=1, custom=line(spanNulls=25000), interval="10s",
        overrides=[{"matcher": {"id": "byRegexp", "options": ".*baseline.*"},
                    "properties": [{"id": "custom.lineStyle", "value": {"fill": "dash", "dash": [10, 10]}},
                                   {"id": "custom.lineInterpolation", "value": "stepAfter"},
                                   {"id": "custom.spanNulls", "value": True}]}],
        options={"legend": {"displayMode": "list", "placement": "bottom"},
                 "tooltip": {"mode": "multi", "sort": "desc"}},
        desc="Dashed = the baseline learned during calibration. Stress rises as RMSSD falls below it."),
  panel("state-timeline", "Sensor on", 16, 42, 8, 8,
        [target(flux("sensor_contact", fn="last", fill="previous"))], interval="1m",
        # Colour from thresholds (works for 1, 1.0 or a 0-1 average).
        thresholds=[{"color": "#3a3f47", "value": None}, {"color": "green", "value": 0.5}],
        options={"showValue": "never", "mergeValues": True, "rowHeight": 0.8,
                 "legend": {"showLegend": False}},
        overrides=[{"matcher": {"id": "byType", "options": "number"},
                    "properties": [{"id": "mappings", "value": [
                        {"type": "range", "options": {"from": 0.5, "to": 1, "result": {"text": "On"}}},
                        {"type": "range", "options": {"from": 0, "to": 0.4999, "result": {"text": "Off"}}}]}]}]),
]
# state-timelines: solid blocks, no lines
for p in panels:
    if p["type"] == "state-timeline":
        p["fieldConfig"]["defaults"]["custom"] = {"fillOpacity": 80, "lineWidth": 0}

dash = {
  "title": "Heart Rate Monitor",
  "uid": "heartratemonitor",
  "tags": ["heartrate"],
  "timezone": "browser",
  "refresh": "5s",
  "time": {"from": "now-3h", "to": "now"},
  "timepicker": {"refresh_intervals": ["5s", "10s", "30s", "1m", "5m"]},
  "schemaVersion": 39,
  "editable": True,
  "graphTooltip": 1,
  "templating": {"list": [
    {"name": "ds", "label": "InfluxDB", "type": "datasource", "query": "influxdb",
     "current": {}, "hide": 0, "refresh": 1},
  ] + NAME_VARS},
  "panels": panels,
  # Game events (sensor.game_events, from MQTT heartrate/events) as markers.
  # Score events from the HA automation start with a sport emoji (🏈 🏒 🏆); the
  # rest are "Mark moment" taps from the device web pages.
  "annotations": {"list": [
    {"builtIn": 1, "name": "Annotations & Alerts", "type": "dashboard", "enable": True, "hide": True,
     "iconColor": "rgba(0, 211, 255, 1)", "datasource": {"type": "grafana", "uid": "-- Grafana --"}},
  ] + [
    {"name": name, "enable": True, "iconColor": color, "datasource": DS,
     "query": q, "textColumn": "state",
     "target": {"refId": "Anno", "query": q, "rawQuery": True, "resultFormat": "table"}}
    for name, color, q in [
      ("Scores", "#FF9830",
       '''SELECT "state" FROM /.*/ WHERE "entity_id" = 'game_events' AND "state" =~ /^(🏈|🏒|🏆)/ AND $timeFilter'''),
      ("Moments", "#5794F2",
       '''SELECT "state" FROM /.*/ WHERE "entity_id" = 'game_events' AND "state" !~ /^(🏈|🏒|🏆)/ AND $timeFilter'''),
    ]]},
}
json.dump(dash, open(sys.argv[1], "w"), indent=2)
