# Smart Home – IoT & Embedded System

An academic smart home prototype integrating embedded control, IoT connectivity, remote device management, and real-time data synchronization.

**Phenikaa University | Embedded Systems Course | March 2026 | Team size: 3**

## Demo

[![Watch the Smart Home demonstration](https://img.youtube.com/vi/7V7sWOPUxp0/0.jpg)](https://youtu.be/7V7sWOPUxp0)

[Watch on YouTube](https://youtu.be/7V7sWOPUxp0)

## Key Features

- LED lighting and fan control through physical buttons, a web dashboard, and connected apps.
- Gate control with RFID, keypad authentication, OTP, and remote commands.
- Automatic gate closing and open-gate alerts.
- Device status synchronization and activity logging through Firebase Realtime Database.
- Voice control through Sinric Pro and Google Home.
- LCD status display and buzzer alerts.

## System Overview

- **Arduino UNO:** Local device control and access-control logic.
- **ESP32:** Wi-Fi connectivity, web dashboard, cloud integration, and remote device control.
- **UART:** Communication between the two microcontrollers.
- **Firebase Realtime Database:** Device state and activity records.

## Technologies

C/C++ (Arduino sketches), Arduino IDE, Arduino UNO, ESP32, Firebase Realtime Database, UART, Wi-Fi, HTTP, Sinric Pro, Google Home.

## My Contribution

**Nguyen Hai Ha — Embedded Systems Developer**

- Designed the hardware architecture and integrated peripheral components.
- Developed Arduino UNO firmware for the smart home prototype.
- Contributed to the technical project report.

## Quality Engineering — Test Design Portfolio

The [test cases](testing/test-cases.csv), [test plan](testing/test-plan.md) and [defect report template](testing/defect-report-template.md) are proposed verification materials prepared for this portfolio. Execution status is Not Run; they do not represent recorded individual test execution or measured results.

| Area | Verification objective |
| --- | --- |
| Functional testing | Verify lighting, fan, and gate operations. |
| Integration testing | Verify communication between embedded and cloud components. |
| UI testing | Verify that dashboard controls and displayed device states are consistent. |
| Data validation | Compare device status and activity records with the prototype's behavior. |
| Error handling | Verify the prototype's behavior during invalid input and connectivity interruptions. |
| Retesting | Recheck affected features after defect resolution. |

## Project Limitations

The prototype depends on network connectivity for IoT functionality, and remote control may experience latency. The interface and physical enclosure are prototype-level. Additional security and usability improvements remain future work.

## Repository Structure

Repository structure:

```text
Smart-Home-Embedded-System/
├── README.md
├── firmware/
│   ├── arduino_uno/
│   │   └── arduino_uno.ino
│   └── esp32/
│       └── esp32.ino
├── docs/
│   └── setup-notes.md
└── testing/
    ├── test-plan.md
    ├── test-cases.csv
    └── defect-report-template.md
```

Firmware contains placeholder configuration values and is supplied for academic review. See [setup notes](docs/setup-notes.md). This prototype is not production-ready; build and hardware execution have not been verified for the sanitized copy.

## Credits

Academic team project for the Embedded Systems course at Phenikaa University.
