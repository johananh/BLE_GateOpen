import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:shared_preferences/shared_preferences.dart';

// --- CONFIGURATION ---
const String SERVICE_UUID   = "4fafc201-1fb5-459e-8fcc-c5c9c331914b";
const String CHAR_CMD_UUID  = "beb5483e-36e1-4688-b7f5-ea07361b26a8"; // Write
const String CHAR_READ_UUID = "d73f322d-a34d-4522-921c-d7b3ca312345"; // Read (Pairing)

void main() {
  runApp(const RelayControlApp());
}

class RelayControlApp extends StatelessWidget {
  const RelayControlApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'Smart Gate',
      theme: ThemeData(
        scaffoldBackgroundColor: const Color(0xFF1A1A1A),
        primarySwatch: Colors.blue,
      ),
      home: const HomePage(),
      debugShowCheckedModeBanner: false,
    );
  }
}

class HomePage extends StatefulWidget {
  const HomePage({super.key});

  @override
  State<HomePage> createState() => _HomePageState();
}

enum AppState { idle, scanning, connecting, pairing, success, error }

class _HomePageState extends State<HomePage> {
  AppState _state = AppState.idle;
  String _statusMessage = "מאתחל...";
  
  StreamSubscription? _scanSubscription;
  BluetoothDevice? _targetDevice;

  @override
  void initState() {
    super.initState();
    _startProcess();
  }

  Future<void> _startProcess() async {
    setState(() {
      _state = AppState.scanning;
      _statusMessage = "מחפש שער..."; // Scanning
    });

    // 1. Permissions & Bluetooth On
    if (!await _checkPermissions()) {
      _handleError("אין הרשאות");
      return;
    }
    if (FlutterBluePlus.adapterStateNow != BluetoothAdapterState.on) {
      try {
        await FlutterBluePlus.turnOn();
      } catch (e) {
        _handleError("בלוטוס כבוי");
        return;
      }
    }

    // 2. Scan
    bool found = false;
    _scanSubscription = FlutterBluePlus.scanResults.listen((results) {
      for (ScanResult r in results) {
        if (r.advertisementData.serviceUuids.contains(Guid(SERVICE_UUID))) {
          _scanSubscription?.cancel();
          found = true;
          _handleFoundDevice(r.device);
          break;
        }
      }
    });

    await FlutterBluePlus.startScan(
      withServices: [Guid(SERVICE_UUID)],
      timeout: const Duration(seconds: 5),
    );

    Future.delayed(const Duration(seconds: 6), () {
      if (!found && _state == AppState.scanning) {
        _handleError("לא נמצא שער בטווח"); // No gate found
      }
    });
  }

  Future<void> _handleFoundDevice(BluetoothDevice device) async {
    _targetDevice = device;
    setState(() {
      _state = AppState.connecting;
      _statusMessage = "מתחבר..."; 
    });

    try {
      await device.connect(autoConnect: false);
      
      // 3. Check Storage: Do we have a key for this specific MAC address?
      final prefs = await SharedPreferences.getInstance();
      final String deviceId = device.remoteId.toString(); // MAC Address
      String? savedPin = prefs.getString(deviceId);

      // 4. Discover Services
      List<BluetoothService> services = await device.discoverServices();
      BluetoothCharacteristic? cmdChar;
      BluetoothCharacteristic? readChar;

      for (var s in services) {
        for (var c in s.characteristics) {
          if (c.uuid == Guid(CHAR_CMD_UUID)) cmdChar = c;
          if (c.uuid == Guid(CHAR_READ_UUID)) readChar = c;
        }
      }

      if (cmdChar == null || readChar == null) {
        throw Exception("שירות לא נתמך");
      }

      // --- BRANCH A: KNOWN DEVICE (WE HAVE KEY) ---
      if (savedPin != null) {
        print("Known Device! Using Key: $savedPin");
        setState(() => _statusMessage = "שולח מפתח...");
        await _openGate(cmdChar, savedPin);
      } 
      
      // --- BRANCH B: NEW DEVICE (TRY TO PAIR) ---
      else {
        print("Unknown Device. Checking Pairing Mode...");
        setState(() {
          _state = AppState.pairing;
          _statusMessage = "בודק מצב צימוד...";
        });

        // Read the Pairing Characteristic
        List<int> value = await readChar.read();
        String remoteValue = utf8.decode(value);

        if (remoteValue == "LOCKED") {
          // Gate is not in pairing mode
          _handleError("גישה נדחתה!\nיש ללחוץ על הכפתור בשער לצימוד"); 
          await device.disconnect();
        } else {
          // SUCCESS! We got a PIN (e.g., "123456")
          print("Pairing Success! Got PIN: $remoteValue");
          
          // 1. Save it forever
          await prefs.setString(deviceId, remoteValue);
          
          // 2. Show Success Message (Do NOT Open Gate)
          setState(() {
             _state = AppState.success;
             _statusMessage = "שער חדש נרשם בהצלחה!"; // New gate registered!
          });

          // 3. Wait 3 seconds and Exit
          Timer(const Duration(seconds: 3), () {
            if (Platform.isAndroid) SystemNavigator.pop();
            else exit(0);
          });
        }
      }

    } catch (e) {
      _handleError("שגיאת תקשורת");
      device.disconnect();
    }
  }

  Future<void> _openGate(BluetoothCharacteristic cmdChar, String pin) async {
    // Write the PIN
    await cmdChar.write(utf8.encode(pin));

    if (mounted) {
      setState(() {
        _state = AppState.success;
        _statusMessage = "דלת נפתחה";
      });
    }

    // Wait and Close
    Timer(const Duration(seconds: 2), () {
      if (Platform.isAndroid) SystemNavigator.pop();
      else exit(0);
    });
  }

  void _handleError(String msg) {
    if (!mounted) return;
    setState(() {
      _state = AppState.error;
      _statusMessage = msg;
    });
  }

  Future<bool> _checkPermissions() async {
    if (Platform.isAndroid) {
      Map<Permission, PermissionStatus> statuses = await [
        Permission.bluetoothScan,
        Permission.bluetoothConnect,
        Permission.location,
      ].request();
      return statuses.values.every((status) => status.isGranted);
    }
    return true;
  }

  @override
  void dispose() {
    _scanSubscription?.cancel();
    _targetDevice?.disconnect();
    super.dispose();
  }

  Widget _buildIcon() {
    switch (_state) {
      case AppState.scanning:
      case AppState.connecting:
        return const CircularProgressIndicator(color: Colors.white);
      case AppState.pairing:
        return const Icon(Icons.vpn_key, color: Colors.amber, size: 80); 
      case AppState.success:
        return const Icon(Icons.check_circle, color: Colors.greenAccent, size: 80);
      case AppState.error:
        return const Icon(Icons.lock_outline, color: Colors.redAccent, size: 80); 
      default:
        return Container();
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: Center(
        child: Padding(
          padding: const EdgeInsets.all(30.0),
          child: Column(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              _buildIcon(),
              const SizedBox(height: 30),
              Text(
                _statusMessage,
                textAlign: TextAlign.center,
                textDirection: TextDirection.rtl,
                style: const TextStyle(color: Colors.white70, fontSize: 22, fontWeight: FontWeight.bold),
              ),
              if (_state == AppState.error) ...[
                const SizedBox(height: 40),
                ElevatedButton(
                  onPressed: _startProcess,
                  child: const Text("נסה שוב"), // Retry
                )
              ]
            ],
          ),
        ),
      ),
    );
  }
}