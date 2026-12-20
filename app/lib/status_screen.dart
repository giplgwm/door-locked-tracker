import 'dart:async';

import 'package:firebase_auth/firebase_auth.dart';
import 'package:firebase_database/firebase_database.dart';
import 'package:material_ui/material_ui.dart';
import 'package:flutter/services.dart';

import 'auth.dart';
import 'calibrate_screen.dart';
import 'device.dart';

/// The device writes lastSeen at least every 5 minutes (firmware HEARTBEAT_INTERVAL_MS).
const offlineAfter = Duration(minutes: 15);

class StatusScreen extends StatefulWidget {
  const StatusScreen({super.key});

  @override
  State<StatusScreen> createState() => _StatusScreenState();
}

class _StatusScreenState extends State<StatusScreen> {
  Future<Device?>? _device;

  @override
  void initState() {
    super.initState();
    _device = Device.findFirst();
  }

  @override
  Widget build(BuildContext context) {
    return FutureBuilder<Device?>(
      future: _device,
      builder: (context, snap) {
        final device = snap.data;
        return Scaffold(
          appBar: AppBar(
            title: const Text('Front door'),
            actions: [
              if (device != null)
                IconButton(
                  tooltip: 'Calibrate',
                  icon: const Icon(Icons.tune),
                  onPressed: () => Navigator.of(context).push(
                    MaterialPageRoute(builder: (_) => CalibrateScreen(device: device)),
                  ),
                ),
              IconButton(
                tooltip: 'Sign out',
                icon: const Icon(Icons.logout),
                onPressed: signOut,
              ),
            ],
          ),
          body: switch (snap) {
            AsyncSnapshot(connectionState: ConnectionState.waiting) =>
              const Center(child: CircularProgressIndicator()),
            AsyncSnapshot(hasError: true) => _Message(
                'Could not read the database: ${snap.error}\n\n'
                'If this account is new, add its UID under /allowedUsers in the Firebase '
                'console (see firebase/README.md), then tap Retry.',
                showUid: true,
                onRetry: () => setState(() => _device = Device.findFirst()),
              ),
            _ when device == null => _Message(
                'No device has reported yet. Power on the sensor and check its serial log.',
                onRetry: () => setState(() => _device = Device.findFirst()),
              ),
            _ => _DeviceStatus(device: device),
          },
        );
      },
    );
  }
}

class _Message extends StatelessWidget {
  const _Message(this.text, {required this.onRetry, this.showUid = false});

  final String text;
  final VoidCallback onRetry;
  final bool showUid;

  @override
  Widget build(BuildContext context) {
    final user = FirebaseAuth.instance.currentUser;
    return Center(
      child: Padding(
        padding: const EdgeInsets.all(24),
        child: Column(mainAxisSize: MainAxisSize.min, children: [
          Text(text, textAlign: TextAlign.center),
          if (showUid && user != null) ...[
            const SizedBox(height: 16),
            Text('Signed in as ${user.email ?? 'unknown email'}', textAlign: TextAlign.center),
            const SizedBox(height: 4),
            SelectableText('UID: ${user.uid}', textAlign: TextAlign.center),
            TextButton.icon(
              icon: const Icon(Icons.copy, size: 18),
              label: const Text('Copy UID'),
              onPressed: () {
                Clipboard.setData(ClipboardData(text: user.uid));
                ScaffoldMessenger.of(context).showSnackBar(const SnackBar(content: Text('UID copied')));
              },
            ),
          ],
          const SizedBox(height: 16),
          OutlinedButton(onPressed: onRetry, child: const Text('Retry')),
        ]),
      ),
    );
  }
}

class _DeviceStatus extends StatefulWidget {
  const _DeviceStatus({required this.device});

  final Device device;

  @override
  State<_DeviceStatus> createState() => _DeviceStatusState();
}

class _DeviceStatusState extends State<_DeviceStatus> {
  late final Timer _tick;

  @override
  void initState() {
    super.initState();
    // Re-evaluate "offline" even when no new data arrives.
    _tick = Timer.periodic(const Duration(seconds: 30), (_) => setState(() {}));
  }

  @override
  void dispose() {
    _tick.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return StreamBuilder<DatabaseEvent>(
      stream: widget.device.state.onValue,
      builder: (context, stateSnap) => StreamBuilder<DatabaseEvent>(
        stream: widget.device.lastSeen.onValue,
        builder: (context, seenSnap) {
          final state = stateSnap.data?.snapshot.value;
          final lock = parseLock(state is Map ? state['lock'] : null);
          final since = _time(state is Map ? state['since'] : null);
          final lastSeen = _time(seenSnap.data?.snapshot.value);
          final offline = lastSeen == null || DateTime.now().difference(lastSeen) > offlineAfter;
          return _StatusView(
            lock: lock,
            since: since,
            lastSeen: lastSeen,
            offline: offline,
            deviceId: widget.device.id,
          );
        },
      ),
    );
  }

  static DateTime? _time(Object? v) => v is num ? DateTime.fromMillisecondsSinceEpoch(v.toInt()) : null;
}

class _StatusView extends StatelessWidget {
  const _StatusView({
    required this.lock,
    required this.since,
    required this.lastSeen,
    required this.offline,
    required this.deviceId,
  });

  final DoorState lock;
  final DateTime? since, lastSeen;
  final bool offline;
  final String deviceId;

  @override
  Widget build(BuildContext context) {
    final scheme = Theme.of(context).colorScheme;
    final (IconData icon, String label, Color color, String? hint) = switch (lock) {
      DoorState.locked => (Icons.lock, 'Locked', Colors.green, null),
      DoorState.unlocked => (Icons.lock_open, 'Unlocked', Colors.orange, null),
      DoorState.unknown => (
          Icons.help_outline,
          'Unknown',
          scheme.outline,
          'The reading matches neither position. The lock may be half-turned, or the magnet may have moved.'
        ),
      DoorState.uncalibrated => (
          Icons.tune,
          'Not calibrated',
          scheme.outline,
          'Tap the calibrate button at the top to record the locked and unlocked positions.'
        ),
      DoorState.sensorError => (
          Icons.error_outline,
          'Sensor error',
          scheme.error,
          'The device cannot read the magnetometer. Check the wiring.'
        ),
      DoorState.none => (Icons.hourglass_empty, 'Waiting…', scheme.outline, null),
    };

    return ListView(
      padding: const EdgeInsets.all(24),
      children: [
        const SizedBox(height: 32),
        Icon(icon, size: 140, color: offline ? scheme.outline : color),
        const SizedBox(height: 16),
        Text(label, textAlign: TextAlign.center, style: Theme.of(context).textTheme.displaySmall),
        if (since != null)
          Text('since ${_fmt(since!)}', textAlign: TextAlign.center),
        if (hint != null) ...[
          const SizedBox(height: 16),
          Text(hint, textAlign: TextAlign.center),
        ],
        if (offline) ...[
          const SizedBox(height: 24),
          Card(
            color: scheme.errorContainer,
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Text(
                lastSeen == null
                    ? 'The device has not checked in yet.'
                    : 'Device offline: last seen ${_fmt(lastSeen!)}. The state above may be out of date.',
                style: TextStyle(color: scheme.onErrorContainer),
              ),
            ),
          ),
        ],
        const SizedBox(height: 32),
        Text(
          '$deviceId${lastSeen != null ? ' · last check-in ${_fmt(lastSeen!)}' : ''}',
          textAlign: TextAlign.center,
          style: Theme.of(context).textTheme.bodySmall,
        ),
      ],
    );
  }

  static String _fmt(DateTime t) {
    final now = DateTime.now();
    String two(int n) => n.toString().padLeft(2, '0');
    final hm = '${two(t.hour)}:${two(t.minute)}';
    final sameDay = t.year == now.year && t.month == now.month && t.day == now.day;
    return sameDay ? hm : '${t.day}/${t.month} $hm';
  }
}
