import 'dart:async';

import 'package:firebase_database/firebase_database.dart';
import 'package:material_ui/material_ui.dart';

import 'device.dart';

/// How long readings are averaged for one capture.
const captureWindow = Duration(seconds: 2);

/// Each new `config/liveNonce` makes the device send live readings for 45 s (firmware
/// LIVE_SESSION_MS). The app bumps it only when this screen opens, when the lock state
/// changes, and on a manual refresh. Nothing bumps it on a timer, so a screen left open
/// can't keep the device streaming (DESIGN.md 5.9). The device also cuts a session off
/// 5 min after it opened and then ignores bumps for 15 min (LIVE_SESSION_MAX_MS,
/// LIVE_COOLDOWN_MS). The app can't see that, so the no-readings text mentions it.
const maxManualRefreshes = 3;
const manualRefreshWindow = Duration(minutes: 1);

/// Readings older than this count as stale.
const liveStaleAfter = Duration(seconds: 3);

/// After a bump, how long to wait for the first reading before suggesting a refresh.
const firstReadingTimeout = Duration(seconds: 10);

/// Separations below this make the classification fragile. The device itself rejects
/// anything below 5 uT (MIN_CAL_SEPARATION_UT).
const minGoodSeparationUt = 30.0;

class CalibrateScreen extends StatefulWidget {
  const CalibrateScreen({super.key, required this.device});

  final Device device;

  @override
  State<CalibrateScreen> createState() => _CalibrateScreenState();
}

enum _Target { unlocked, locked }

class _CalibrateScreenState extends State<CalibrateScreen> {
  StreamSubscription<DatabaseEvent>? _liveSub;
  StreamSubscription<DatabaseEvent>? _lockSub;
  Timer? _tick; // re-renders once a second so staleness and the refresh cap show up

  bool _firstLiveEvent = true; // the first event is whatever was left from the last session
  Vec3? _live;
  DateTime? _liveAt;

  bool _firstLockEvent = true; // the first event is the current state, not a change
  Object? _lock;
  DateTime? _bumpedAt;
  final List<DateTime> _manualRefreshes = [];

  _Target? _capturing;
  final List<Vec3> _captureBuf = [];
  Vec3? _unlocked, _locked;
  bool _saving = false;
  String? _message;

  @override
  void initState() {
    super.initState();
    _liveSub = widget.device.live.onValue.listen(_onLive);
    _lockSub = widget.device.state.child('lock').onValue.listen(_onLock);
    _tick = Timer.periodic(const Duration(seconds: 1), (_) => setState(() {}));
    _bumpNonce();
  }

  @override
  void dispose() {
    _liveSub?.cancel();
    _lockSub?.cancel();
    _tick?.cancel();
    super.dispose();
  }

  void _bumpNonce() {
    // Any new value opens/extends the session; seconds since epoch is unique enough.
    // Two bumps in the same second write the same value, which is fine: the session that
    // the first one opened is still running.
    final now = DateTime.now();
    _bumpedAt = now;
    widget.device.liveNonce.set(now.millisecondsSinceEpoch ~/ 1000);
  }

  void _onLock(DatabaseEvent e) {
    final lock = e.snapshot.value;
    if (_firstLockEvent) {
      _firstLockEvent = false;
    } else if (lock != _lock) {
      _bumpNonce(); // the user is turning the lock: make sure readings are flowing
    }
    _lock = lock;
  }

  /// When the next manual refresh is allowed, or null if it is allowed now.
  DateTime? get _refreshAvailableAt {
    final cutoff = DateTime.now().subtract(manualRefreshWindow);
    _manualRefreshes.removeWhere((t) => t.isBefore(cutoff));
    if (_manualRefreshes.length < maxManualRefreshes) return null;
    return _manualRefreshes.first.add(manualRefreshWindow);
  }

  void _refresh() {
    if (_refreshAvailableAt != null) return;
    setState(() {
      _manualRefreshes.add(DateTime.now());
      _message = null;
    });
    _bumpNonce();
  }

  void _onLive(DatabaseEvent e) {
    if (_firstLiveEvent) {
      _firstLiveEvent = false;
      return;
    }
    final v = Vec3.fromJson(e.snapshot.value);
    if (v == null) return;
    setState(() {
      _live = v;
      _liveAt = DateTime.now();
      if (_capturing != null) _captureBuf.add(v);
    });
  }

  bool get _liveFresh => _liveAt != null && DateTime.now().difference(_liveAt!) < liveStaleAfter;

  /// No fresh readings, and the last bump is too old to still be waiting for them: the
  /// session ended (45 s after the bump), was cut off, or the device didn't answer.
  bool get _needsRefresh =>
      !_liveFresh && (_bumpedAt == null || DateTime.now().difference(_bumpedAt!) > firstReadingTimeout);

  Future<void> _capture(_Target target) async {
    setState(() {
      _capturing = target;
      _captureBuf.clear();
      _message = null;
    });
    await Future<void>.delayed(captureWindow);
    if (!mounted) return;
    setState(() {
      if (_captureBuf.length < 3) {
        // Only readings that arrived during the window are in the buffer, so old values
        // can't be averaged. Few readings means the session ended or the device is offline.
        _message = 'Not enough live readings arrived. Tap refresh and try again. Is the device online?';
      } else {
        final avg = Vec3.average(_captureBuf);
        if (target == _Target.unlocked) {
          _unlocked = avg;
        } else {
          _locked = avg;
        }
      }
      _capturing = null;
    });
  }

  Future<void> _save() async {
    setState(() {
      _saving = true;
      _message = null;
    });
    try {
      await widget.device.calibration.set({
        'unlocked': _unlocked!.toJson(),
        'locked': _locked!.toJson(),
        'savedAt': ServerValue.timestamp,
      });
      if (mounted) Navigator.of(context).pop();
    } catch (e) {
      setState(() => _message = 'Saving failed: $e');
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  Future<void> _reset() async {
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: const Text('Clear calibration?'),
        content: const Text('The device will report "not calibrated" until you calibrate again.'),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
          TextButton(onPressed: () => Navigator.pop(ctx, true), child: const Text('Clear')),
        ],
      ),
    );
    if (ok == true) await widget.device.calibration.remove();
  }

  @override
  Widget build(BuildContext context) {
    final theme = Theme.of(context);
    final sep = (_unlocked != null && _locked != null) ? _unlocked!.distanceTo(_locked!) : null;
    final refreshAt = _refreshAvailableAt;
    final refreshIn = refreshAt == null ? null : refreshAt.difference(DateTime.now()).inSeconds + 1;
    final onRefresh = refreshAt == null ? _refresh : null;

    final String liveTitle, liveSubtitle;
    if (_liveFresh) {
      liveTitle = '|B| = ${_live!.magnitude.toStringAsFixed(1)} µT';
      liveSubtitle = 'x ${_live!.x.toStringAsFixed(1)}   y ${_live!.y.toStringAsFixed(1)}   '
          'z ${_live!.z.toStringAsFixed(1)}';
    } else if (_needsRefresh) {
      liveTitle = 'No live readings — tap refresh';
      liveSubtitle = 'Each refresh gives about 45 s of readings. The device must be online. '
          'It stops sending after 5 minutes in a row; if refresh does nothing, try again in '
          '15 minutes.';
    } else {
      liveTitle = 'Waiting for live readings…';
      liveSubtitle = 'This can take a few seconds. The device must be online.';
    }

    return Scaffold(
      appBar: AppBar(
        title: const Text('Calibrate'),
        actions: [
          IconButton(
            tooltip: refreshIn == null ? 'Refresh live readings' : 'Refresh available in $refreshIn s',
            icon: const Icon(Icons.refresh),
            onPressed: onRefresh,
          ),
          IconButton(tooltip: 'Clear calibration', icon: const Icon(Icons.delete_outline), onPressed: _reset),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.all(24),
        children: [
          Card(
            child: Column(children: [
              ListTile(
                leading: Icon(_liveFresh ? Icons.sensors : Icons.sensors_off),
                title: Text(liveTitle),
                subtitle: Text(liveSubtitle),
              ),
              if (_needsRefresh)
                Padding(
                  padding: const EdgeInsets.fromLTRB(16, 0, 16, 12),
                  child: Row(children: [
                    FilledButton.tonalIcon(
                      onPressed: onRefresh,
                      icon: const Icon(Icons.refresh),
                      label: const Text('Refresh'),
                    ),
                    const SizedBox(width: 16),
                    if (refreshIn != null) Expanded(child: Text('Available again in $refreshIn s')),
                  ]),
                ),
            ]),
          ),
          const SizedBox(height: 24),
          _Step(
            number: 1,
            text: 'Turn the lock to UNLOCKED, let go, then tap Capture.',
            value: _unlocked,
            busy: _capturing == _Target.unlocked,
            onCapture: _capturing == null && _liveFresh ? () => _capture(_Target.unlocked) : null,
          ),
          _Step(
            number: 2,
            text: 'Turn the lock to LOCKED, let go, then tap Capture.',
            value: _locked,
            busy: _capturing == _Target.locked,
            onCapture: _capturing == null && _liveFresh ? () => _capture(_Target.locked) : null,
          ),
          if (sep != null) ...[
            const SizedBox(height: 8),
            Text(
              'Separation: ${sep.toStringAsFixed(1)} µT',
              style: theme.textTheme.titleMedium,
            ),
            if (sep < minGoodSeparationUt)
              Text(
                'That is small. Detection may be unreliable. Try moving the magnet closer to the '
                'sensor or mounting it so turning the lock moves it further.',
                style: TextStyle(color: theme.colorScheme.error),
              ),
          ],
          if (_message != null) ...[
            const SizedBox(height: 16),
            Text(_message!, style: TextStyle(color: theme.colorScheme.error)),
          ],
          const SizedBox(height: 24),
          FilledButton(
            onPressed: sep != null && sep >= 5 && !_saving && _capturing == null ? _save : null,
            child: const Text('Save to device'),
          ),
        ],
      ),
    );
  }
}

class _Step extends StatelessWidget {
  const _Step({
    required this.number,
    required this.text,
    required this.value,
    required this.busy,
    required this.onCapture,
  });

  final int number;
  final String text;
  final Vec3? value;
  final bool busy;
  final VoidCallback? onCapture;

  @override
  Widget build(BuildContext context) {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Text('Step $number', style: Theme.of(context).textTheme.titleMedium),
          const SizedBox(height: 4),
          Text(text),
          const SizedBox(height: 12),
          Row(children: [
            FilledButton.tonal(
              onPressed: onCapture,
              child: busy
                  ? const SizedBox.square(dimension: 18, child: CircularProgressIndicator(strokeWidth: 2))
                  : Text(value == null ? 'Capture' : 'Recapture'),
            ),
            const SizedBox(width: 16),
            if (value != null)
              Expanded(
                child: Text(
                  '(${value!.x.toStringAsFixed(1)}, ${value!.y.toStringAsFixed(1)}, ${value!.z.toStringAsFixed(1)})',
                ),
              ),
          ]),
        ]),
      ),
    );
  }
}
