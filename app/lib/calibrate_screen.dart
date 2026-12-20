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

/// Threshold slider range and step, and the smallest gap kept between the two thresholds
/// (the hysteresis band).
const thresholdMin = 0.05, thresholdMax = 0.95, thresholdStep = 0.05;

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
  StreamSubscription<DatabaseEvent>? _calSub;
  StreamSubscription<DatabaseEvent>? _thrSub;
  Timer? _tick; // re-renders once a second so staleness and the refresh cap show up

  bool _firstLiveEvent = true; // the first event is whatever was left from the last session
  Vec3? _live;
  bool _liveOverflow = false; // the sensor's range was exceeded; _live is the last in-range value
  DateTime? _liveAt;

  bool _firstLockEvent = true; // the first event is the current state, not a change
  Object? _lock;
  DateTime? _bumpedAt;
  final List<DateTime> _manualRefreshes = [];

  _Target? _capturing;
  final List<Vec3> _captureBuf = [];
  bool _captureOverflow = false; // any reading in the capture window overflowed
  bool _captureFlagMissing = false; // a reading had no overflow flag (firmware before 2.5)
  Vec3? _unlocked, _locked;
  // null: not known, because the readings came from firmware without the overflow flag.
  bool? _unlockedOverflow, _lockedOverflow;
  bool _saving = false;
  String? _message;

  // The calibration and thresholds the device is using (as stored in the database).
  Vec3? _savedUnlocked, _savedLocked;
  bool _savedOverflowIsLocked = false; // saved unlockedOverflow is explicitly false
  Thresholds? _savedThr; // null: none saved, the firmware uses its defaults
  Thresholds? _editThr; // null: not edited, show the saved value
  bool _savingThr = false;
  String? _thrMessage;

  @override
  void initState() {
    super.initState();
    _liveSub = widget.device.live.onValue.listen(_onLive);
    _lockSub = widget.device.state.child('lock').onValue.listen(_onLock);
    _calSub = widget.device.calibration.onValue.listen((e) {
      final v = e.snapshot.value;
      setState(() {
        _savedUnlocked = v is Map ? Vec3.fromJson(v['unlocked']) : null;
        _savedLocked = v is Map ? Vec3.fromJson(v['locked']) : null;
        _savedOverflowIsLocked = v is Map && v['unlockedOverflow'] == false;
      });
    });
    _thrSub = widget.device.thresholds.onValue.listen((e) {
      setState(() => _savedThr = Thresholds.fromJson(e.snapshot.value));
    });
    _tick = Timer.periodic(const Duration(seconds: 1), (_) => setState(() {}));
    _bumpNonce();
  }

  @override
  void dispose() {
    _liveSub?.cancel();
    _lockSub?.cancel();
    _calSub?.cancel();
    _thrSub?.cancel();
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
    final raw = e.snapshot.value;
    final v = Vec3.fromJson(raw);
    if (v == null) return;
    // Firmware 2.5+: true if any sample since the previous live write overflowed.
    final flag = raw is Map ? raw['overflow'] : null;
    final overflow = flag == true;
    setState(() {
      _live = v;
      _liveOverflow = overflow;
      _liveAt = DateTime.now();
      if (_capturing != null) {
        _captureBuf.add(v);
        _captureOverflow |= overflow;
        _captureFlagMissing |= flag is! bool;
      }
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
      _captureOverflow = false;
      _captureFlagMissing = false;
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
        // An overflow seen is certain; "no overflow" needs every reading to carry the flag.
        final overflow = _captureOverflow ? true : (_captureFlagMissing ? null : false);
        if (target == _Target.unlocked) {
          _unlocked = avg;
          _unlockedOverflow = overflow;
        } else {
          _locked = avg;
          _lockedOverflow = overflow;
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
        // The device counts overflow as locked only if unlockedOverflow is false
        // (DESIGN.md 5.2); left out when unknown. lockedOverflow is a record for people.
        if (_unlockedOverflow != null) 'unlockedOverflow': _unlockedOverflow,
        if (_lockedOverflow != null) 'lockedOverflow': _lockedOverflow,
        'savedAt': ServerValue.timestamp,
      });
      if (mounted) Navigator.of(context).pop();
    } catch (e) {
      setState(() => _message = 'Saving failed: $e');
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  Thresholds get _effectiveThr => _savedThr ?? Thresholds.defaults;
  Thresholds get _shownThr => _editThr ?? _effectiveThr;

  void _onThresholdsChanged(RangeValues v) {
    // Snap to the step (the slider's divisions can leave float noise like 0.15000000000000002).
    double snap(double x) => (x / thresholdStep).round() * thresholdStep;
    final unlock = double.parse(snap(v.start).toStringAsFixed(2));
    final lock = double.parse(snap(v.end).toStringAsFixed(2));
    if (lock - unlock < thresholdStep - 1e-9) return; // keep a hysteresis band
    setState(() {
      _editThr = Thresholds(lock, unlock);
      _thrMessage = null;
    });
  }

  Future<void> _saveThresholds(Thresholds? thr) async {
    setState(() {
      _savingThr = true;
      _thrMessage = null;
    });
    try {
      if (thr == null) {
        await widget.device.thresholds.remove();
      } else {
        await widget.device.thresholds.set(thr.toJson());
      }
      if (mounted) setState(() => _editThr = null);
    } catch (e) {
      if (mounted) setState(() => _thrMessage = 'Saving failed: $e');
    } finally {
      if (mounted) setState(() => _savingThr = false);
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
    if (_liveFresh && _liveOverflow) {
      liveTitle = 'Overflow: field beyond the sensor\'s range';
      liveSubtitle = 'The magnet is very close. Last in-range reading: '
          'x ${_live!.x.toStringAsFixed(1)}   y ${_live!.y.toStringAsFixed(1)}   '
          'z ${_live!.z.toStringAsFixed(1)}';
    } else if (_liveFresh) {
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
            note: _unlocked == null
                ? null
                : switch (_unlockedOverflow) {
                    true => 'The sensor overflowed here, so it can\'t tell an unlocked door from a '
                        'very close magnet: overflow will read as unknown. Move the magnet or sensor '
                        'further apart and recapture.',
                    null => 'The device didn\'t report overflow (firmware before 2.5), so overflow will '
                        'read as unknown. Update the firmware and recapture to count it as locked.',
                    false => null,
                  },
            noteIsError: true,
          ),
          _Step(
            number: 2,
            text: 'Turn the lock to LOCKED, let go, then tap Capture.',
            value: _locked,
            busy: _capturing == _Target.locked,
            onCapture: _capturing == null && _liveFresh ? () => _capture(_Target.locked) : null,
            note: _locked != null && _lockedOverflow == true
                ? 'The sensor overflows when locked. '
                    '${_unlockedOverflow == false ? 'That\'s fine: overflow counts as locked. ' : ''}'
                    'The captured value is the last in-range reading on the way.'
                : null,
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
          const SizedBox(height: 32),
          _thresholdsCard(theme),
        ],
      ),
    );
  }

  Widget _thresholdsCard(ThemeData theme) {
    String pct(double t) => '${(t * 100).round()}%';
    final shown = _shownThr;
    final edited = _editThr != null && _editThr != _effectiveThr;

    final haveCal = _savedUnlocked != null && _savedLocked != null;
    final t = haveCal && _liveFresh ? _live!.positionBetween(_savedUnlocked!, _savedLocked!) : null;
    final String position;
    if (!haveCal) {
      position = 'Save a calibration to see where the live reading sits.';
    } else if (_liveFresh && _liveOverflow) {
      position = _savedOverflowIsLocked
          ? 'Live position: overflow, locked'
          : 'Live position: overflow, unknown (the saved calibration doesn\'t confirm the '
              'unlocked reading was in range)';
    } else if (t == null) {
      position = 'Live position: no live readings.';
    } else {
      final verdict = t > shown.lockAbove
          ? 'locked'
          : t < shown.unlockBelow
              ? 'unlocked'
              : 'in between (keeps the previous state)';
      position = 'Live position: ${pct(t)}, $verdict';
    }

    double clamp(double v) => v.clamp(thresholdMin, thresholdMax).toDouble();
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Text('Detection thresholds', style: theme.textTheme.titleMedium),
          const SizedBox(height: 4),
          const Text(
            'Position is 0% at the saved unlocked reading and 100% at the saved locked reading; '
            'past 100% (magnet even closer) still counts as locked. The field grows sharply as '
            'the magnet nears the sensor, so keep the locked cutoff well below 100% to catch '
            'every lock. Between the two cutoffs the device keeps its previous state.',
          ),
          const SizedBox(height: 12),
          Text(position, style: theme.textTheme.bodyLarge),
          RangeSlider(
            values: RangeValues(clamp(shown.unlockBelow), clamp(shown.lockAbove)),
            min: thresholdMin,
            max: thresholdMax,
            divisions: ((thresholdMax - thresholdMin) / thresholdStep).round(),
            labels: RangeLabels('Unlocked < ${pct(shown.unlockBelow)}', 'Locked > ${pct(shown.lockAbove)}'),
            onChanged: _savingThr ? null : _onThresholdsChanged,
          ),
          Text(
            'Unlocked below ${pct(shown.unlockBelow)} · locked above ${pct(shown.lockAbove)}'
            '${!edited && _savedThr == null ? ' (defaults)' : ''}',
          ),
          if (_thrMessage != null) ...[
            const SizedBox(height: 8),
            Text(_thrMessage!, style: TextStyle(color: theme.colorScheme.error)),
          ],
          const SizedBox(height: 12),
          Row(children: [
            FilledButton.tonal(
              onPressed: edited && !_savingThr ? () => _saveThresholds(_editThr) : null,
              child: const Text('Save thresholds'),
            ),
            const SizedBox(width: 12),
            TextButton(
              onPressed: _savedThr != null && !_savingThr ? () => _saveThresholds(null) : null,
              child: const Text('Use defaults'),
            ),
          ]),
        ]),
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
    this.note,
    this.noteIsError = false,
  });

  final int number;
  final String text;
  final Vec3? value;
  final bool busy;
  final VoidCallback? onCapture;
  final String? note;
  final bool noteIsError;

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
          if (note != null) ...[
            const SizedBox(height: 8),
            Text(note!, style: noteIsError ? TextStyle(color: Theme.of(context).colorScheme.error) : null),
          ],
        ]),
      ),
    );
  }
}
