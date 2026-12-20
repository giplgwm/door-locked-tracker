import 'dart:math' as math;

import 'package:firebase_database/firebase_database.dart';

/// A magnetometer reading in microtesla.
class Vec3 {
  const Vec3(this.x, this.y, this.z);

  final double x, y, z;

  static Vec3? fromJson(Object? v) {
    if (v is! Map) return null;
    final x = v['x'], y = v['y'], z = v['z'];
    if (x is! num || y is! num || z is! num) return null;
    return Vec3(x.toDouble(), y.toDouble(), z.toDouble());
  }

  Map<String, double> toJson() => {'x': x, 'y': y, 'z': z};

  double get magnitude => math.sqrt(x * x + y * y + z * z);

  double distanceTo(Vec3 o) => Vec3(x - o.x, y - o.y, z - o.z).magnitude;

  static Vec3 average(List<Vec3> vs) {
    var sx = 0.0, sy = 0.0, sz = 0.0;
    for (final v in vs) {
      sx += v.x;
      sy += v.y;
      sz += v.z;
    }
    return Vec3(sx / vs.length, sy / vs.length, sz / vs.length);
  }
}

/// Lock state as written by the firmware to `/devices/{id}/state/lock`.
enum DoorState { locked, unlocked, unknown, uncalibrated, sensorError, none }

DoorState parseLock(Object? v) => switch (v) {
      'locked' => DoorState.locked,
      'unlocked' => DoorState.unlocked,
      'unknown' => DoorState.unknown,
      'uncalibrated' => DoorState.uncalibrated,
      'sensor_error' => DoorState.sensorError,
      _ => DoorState.none,
    };

/// Paths under `/devices/{id}`. The layout is documented in DESIGN.md section 6.
class Device {
  Device(this.id) : ref = FirebaseDatabase.instance.ref('devices/$id');

  final String id;
  final DatabaseReference ref;

  DatabaseReference get state => ref.child('state');
  DatabaseReference get lastSeen => ref.child('lastSeen');
  DatabaseReference get live => ref.child('live');
  DatabaseReference get calibration => ref.child('config/calibration');
  DatabaseReference get liveNonce => ref.child('config/liveNonce');

  /// The first device in the database. This app is built for a single door.
  static Future<Device?> findFirst() async {
    final snap = await FirebaseDatabase.instance.ref('devices').orderByKey().limitToFirst(1).get();
    if (!snap.exists || snap.children.isEmpty) return null;
    return Device(snap.children.first.key!);
  }
}
