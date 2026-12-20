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

  /// Position along the line from [unlocked] (0) to [locked] (1), as the firmware computes
  /// it (Classifier.cpp). Null if the two references coincide.
  double? positionBetween(Vec3 unlocked, Vec3 locked) {
    final ax = locked.x - unlocked.x, ay = locked.y - unlocked.y, az = locked.z - unlocked.z;
    final len2 = ax * ax + ay * ay + az * az;
    if (len2 == 0) return null;
    return ((x - unlocked.x) * ax + (y - unlocked.y) * ay + (z - unlocked.z) * az) / len2;
  }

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

/// Detection thresholds on the position t (0 = unlocked reference, 1 = locked reference),
/// stored at `config/thresholds`. Absent means the firmware defaults below.
class Thresholds {
  const Thresholds(this.lockAbove, this.unlockBelow);

  final double lockAbove, unlockBelow;

  /// Must match LOCK_T_HIGH / LOCK_T_LOW in firmware/include/config.h.
  static const defaults = Thresholds(0.30, 0.15);

  /// The firmware ignores anything else and uses its defaults.
  bool get valid => unlockBelow > 0 && unlockBelow < lockAbove && lockAbove < 1;

  static Thresholds? fromJson(Object? v) {
    if (v is! Map) return null;
    final lock = v['lockAbove'], unlock = v['unlockBelow'];
    if (lock is! num || unlock is! num) return null;
    final t = Thresholds(lock.toDouble(), unlock.toDouble());
    return t.valid ? t : null;
  }

  Map<String, double> toJson() => {'lockAbove': lockAbove, 'unlockBelow': unlockBelow};

  @override
  bool operator ==(Object other) =>
      other is Thresholds && other.lockAbove == lockAbove && other.unlockBelow == unlockBelow;

  @override
  int get hashCode => Object.hash(lockAbove, unlockBelow);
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
  DatabaseReference get thresholds => ref.child('config/thresholds');

  /// The first device in the database. This app is built for a single door.
  static Future<Device?> findFirst() async {
    final snap = await FirebaseDatabase.instance.ref('devices').orderByKey().limitToFirst(1).get();
    if (!snap.exists || snap.children.isEmpty) return null;
    return Device(snap.children.first.key!);
  }
}
