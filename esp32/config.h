// Configuration du projet MART PHARMACEUTICAL

// Wi-Fi (ne mets pas ton vrai mot de passe ici si le dépôt est public)
#define WIFI_SSID     "NOM_DU_WIFI"
#define WIFI_PASSWORD "MOT_DE_PASSE"

// Serveur qui reçoit les données (vers la base Oracle)
#define SERVER_URL    "http://192.168.1.10:8080/api/mouvement"

// Lecteur RFID RC522 (SPI)
#define RFID_SS_PIN   5
#define RFID_RST_PIN  22

// Balance : capteur HX711
#define HX711_DT_PIN  16
#define HX711_SCK_PIN 4

// Tolérance de la balance (en grammes)
#define TOLERANCE_G   0.5
