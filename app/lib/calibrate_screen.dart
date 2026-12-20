import 'dart:async';

import 'package:firebase_database/firebase_database.dart';
import 'package:material_ui/material_ui.dart';

import 'device.dart';

/// How long readings are averaged for one capture.
const captureWindow = Duration(seconds: 2);

/// Re-sent while this screen is open. The device keeps sending live readings for 45 s
/// after each bump (firmware LIVE_SESSION_MS), so the session ends by itself if the app
/// goes away.
const nonceInterval = Duration(seconds: 20);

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
  Timer? _nonceTimer;

  bool _firstLiveEvent = true; // the first event is whatever was left from the last session
  Vec3? _live;
  DateTime? _liveAt;

  _Target? _capturing;
  final List<Vec3> _captureBuf = [];
  Vec3? _unlocked, _locked;
  bool _saving = false;
  String? _message;

  @override
  void initState() {
    super.initState();
    _liveSub = widget.device.live.onValue.listen(_onLive);
    _bumpNonce();
    _nonceTimer = Timer.periodic(nonceInterval, (_) => _bumpNonce());
  }

  @override
  void dispose() {
    _liveSub?.cancel();
    _nonceTimer?.cancel();
    super.dispose();
  }

  void _bumpNonce() {
    // Any new value opens/extends the session; seconds since epoch is unique enough.
    widget.device.liveNonce.set(DateTime.now().millisecondsSinceEpoch ~/ 1000);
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

  bool get _liveFresh => _liveAt != null && DateTime.now().difference(_liveAt!) < const Duration(seconds: 3);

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
        _message = 'Not enough live readings arrived. Is the device online?';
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

    return Scaffold(
      appBar: AppBar(
        title: const Text('Calibrate'),
        actions: [
          IconButton(tooltip: 'Clear calibration', icon: const Icon(Icons.delete_outline), onPressed: _reset),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.all(24),
        children: [
          Card(
            child: ListTile(
              leading: Icon(_liveFresh ? Icons.sensors : Icons.sensors_off),
              title: Text(_live == null
                  ? 'Waiting for live readings…'
                  : '|B| = ${_live!.magnitude.toStringAsFixed(1)} µT'),
              subtitle: Text(_live == null
                  ? 'This can take a few seconds. The device must be online.'
                  : 'x ${_live!.x.toStringAsFixed(1)}   y ${_live!.y.toStringAsFixed(1)}   '
                      'z ${_live!.z.toStringAsFixed(1)}${_liveFresh ? '' : '   (stale)'}'),
            ),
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
