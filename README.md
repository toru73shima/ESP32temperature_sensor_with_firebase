# ESP32temperature_sensor_with_firebase
This project monitors temperatures using an ESP32-C3 sensor node and displays them on a smartphone via Firebase. Readings are sent to Firebase Realtime Database for live and historical tracking, with authentication rules protecting access. Automated retention prunes older history, while a web or mobile UI lets you check current values anytime.
Before using it, change the firebaseConfig in index.html to the values from your own Firebase project.
