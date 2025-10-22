#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <HTTPClient.h>
#include <Adafruit_AHTX0.h>
#include <AudioOutputI2S.h>
#include <AudioFileSourceHTTP.h>
#include <AudioFileSourceBuffer.h>
#include <AudioGeneratorMP3.h>

Adafruit_AHTX0 aht;

// ==== WiFi & API ====
const char* ssid = "BitHacks";
const char* password = "BitHacks2025!";
const String GEMINI_API_KEY = "AIzaSyBLZeoGdcUpHobGo2BJsSvNFy7UWmPxK9E";
const String WEATHER_API_KEY = "5d92be182d9bc655556e2e036ec42bb5";
const String MURF_API_KEY = "YOUR_MURF_API_KEY"; // Add your Murf API key here
const char* geminiHost = "generativelanguage.googleapis.com";
const char* weatherHost = "api.openweathermap.org";
const char* murfHost = "api.murf.ai";
const int httpsPort = 443;

// Location coordinates (replace with actual location or add GPS)
const float latitude = 33.6405;
const float longitude = -117.8389;

// ==== I2C Pins ====
#define I2C_SDA 8
#define I2C_SCL 9

// ==== Audio Pins ====
#define I2S_BCLK 26  // Bit clock pin
#define I2S_LRC 25   // Left/right clock pin
#define I2S_DOUT 27  // Data out pin

// ==== OLED ====
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define SCREEN_ADDRESS 0x3C

TwoWire I2COLED = TwoWire(0);
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &I2COLED);

// ==== Pins ====
#define SOUND_PIN 4
#define BLUE_LED 42
#define RED_LED 41

// ==== Audio Setup ====
AudioOutputI2S *output;
AudioFileSourceHTTP *file;
AudioFileSourceBuffer *buff;
AudioGeneratorMP3 *mp3;
String audioUrl = "";

volatile int clapCount = 0;
volatile unsigned long lastClapTime = 0;
unsigned long lastCheck = 0;
unsigned long lastWeatherCheck = 0;
const int CLAP_WINDOW = 1500; // ms
const int WEATHER_CHECK_INTERVAL = 300000; // 5 minutes in ms

// Temperature adjustment offset
volatile float tempOffset = 0.0;

// Weather data storage
String currentWeather = "";
float outsideTemp = 0;
float outsideHumidity = 0;
float windSpeed = 0;
String weatherDescription = "";

// TTS Status
bool ttsPlaying = false;
bool ttsPending = false;

void IRAM_ATTR onClap() {
  unsigned long now = millis();
  if (now - lastClapTime > 50) { // debounce
    clapCount++;
    lastClapTime = now;
  }
}

void connectToWiFi() {
  Serial.print("Connecting to WiFi");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi connected!");
}

String fetchWeatherData() {
  WiFiClientSecure client;
  client.setInsecure();
  
  HTTPClient http;
  String url = "https://api.openweathermap.org/data/2.5/weather?lat=" + 
               String(latitude) + "&lon=" + String(longitude) + 
               "&units=metric&appid=" + WEATHER_API_KEY;
  
  http.begin(url.c_str());
  int httpCode = http.GET();
  
  if (httpCode != HTTP_CODE_OK) {
    Serial.printf("Weather API request failed, error: %s\n", http.errorToString(httpCode).c_str());
    return "{}";
  }
  
  String payload = http.getString();
  http.end();
  
  // Parse weather data
  DynamicJsonDocument doc(2048);
  DeserializationError err = deserializeJson(doc, payload);
  
  if (err) {
    Serial.print("Weather JSON parse failed: ");
    Serial.println(err.c_str());
    return "{}";
  }
  
  // Extract weather data
  outsideTemp = doc["main"]["temp"];
  outsideHumidity = doc["main"]["humidity"];
  windSpeed = doc["wind"]["speed"];
  weatherDescription = doc["weather"][0]["description"].as<String>();
  
  // Create a weather summary for logs
  String summary = "Weather: " + weatherDescription + 
                   ", Temp: " + String(outsideTemp) + "°C" +
                   ", Humidity: " + String(outsideHumidity) + "%" +
                   ", Wind: " + String(windSpeed) + " m/s";
  
  Serial.println(summary);
  return payload;
}

String callGeminiAPI(String insideTemp, String insideHumidity, String weatherData) {
  WiFiClientSecure client;
  client.setInsecure();

  if (!client.connect(geminiHost, httpsPort)) {
    Serial.println("Connection to Gemini failed!");
    return "Connection failed";
  }

  HTTPClient http;
  String serverPath = "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:generateContent?key=" + GEMINI_API_KEY;
  http.begin(serverPath.c_str());
  http.addHeader("Content-Type", "application/json");

  // Create prompt with weather data
  String userPrompt = "Given the following weather data: " + weatherData + 
                      " and indoor conditions: Temperature: " + insideTemp + 
                      "°C, Humidity: " + insideHumidity + 
                      "%, provide a one-line weather summary for the user that's practical and helpful. " +
                      "Keep it short and simple. Ex: Don't forget an umbrella! or Put on your sunglasses! " +
                      "Keep it very brief, under 100 characters. Talk in gen z slang (bruh, chill, etc)";

  String payload = "{\"contents\":[{\"parts\":[{\"text\":\"" + userPrompt + "\"}]}]}";
  
  int httpResponseCode = http.POST(payload);
  
  if (httpResponseCode != HTTP_CODE_OK) {
    Serial.print("Gemini API Error: ");
    Serial.println(httpResponseCode);
    return "API Error: " + String(httpResponseCode);
  }
  
  String rawResponse = http.getString();
  http.end();

  DynamicJsonDocument doc(16384);
  DeserializationError err = deserializeJson(doc, rawResponse);

  if (err) {
    Serial.print("JSON parse failed: ");
    Serial.println(err.c_str());
    return "JSON parse error";
  }

  const char* response = doc["candidates"][0]["content"]["parts"][0]["text"];
  String weatherSummary = String(response);
  
  // Request TTS audio for the new weather summary
  requestTTS(weatherSummary);
  
  return weatherSummary;
}

// Function to generate TTS using Murf API
void requestTTS(String textToSpeak) {
  WiFiClientSecure client;
  client.setInsecure();
  
  if (!client.connect(murfHost, httpsPort)) {
    Serial.println("Connection to Murf failed!");
    return;
  }
  
  HTTPClient http;
  String serverPath = "https://api.murf.ai/v1/speech/generate";
  http.begin(serverPath.c_str());
  
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");
  http.addHeader("api-key", MURF_API_KEY);
  
  // Escape quotes in the text
  textToSpeak.replace("\"", "\\\"");
  
  String payload = "{\"voiceId\":\"en-US-emma\",\"text\":\"" + textToSpeak + "\"}";
  
  int httpResponseCode = http.POST(payload);
  
  if (httpResponseCode != HTTP_CODE_OK) {
    Serial.print("Murf API Error: ");
    Serial.println(httpResponseCode);
    return;
  }
  
  String response = http.getString();
  http.end();
  
  // Parse the JSON response to get audio URL
  DynamicJsonDocument doc(2048);
  DeserializationError err = deserializeJson(doc, response);
  
  if (err) {
    Serial.print("TTS JSON parse failed: ");
    Serial.println(err.c_str());
    return;
  }
  
  // Get the audio URL from the response
  if (doc.containsKey("audio_url")) {
    audioUrl = doc["audio_url"].as<String>();
    Serial.println("TTS Audio URL received: " + audioUrl);
    ttsPending = true; // Mark that we have new audio to play
  } else {
    Serial.println("No audio URL in response");
  }
}

// Function to start playing the TTS audio
void playTTS() {
  if (audioUrl == "") {
    Serial.println("No audio URL available");
    return;
  }
  
  if (ttsPlaying) {
    // Stop any currently playing audio
    if (mp3) {
      mp3->stop();
      delete mp3;
      mp3 = nullptr;
    }
    if (buff) {
      delete buff;
      buff = nullptr;
    }
    if (file) {
      delete file;
      file = nullptr;
    }
    ttsPlaying = false;
  }
  
  // Start playing the new audio
  file = new AudioFileSourceHTTP(audioUrl.c_str());
  buff = new AudioFileSourceBuffer(file, 2048);
  mp3 = new AudioGeneratorMP3();
  
  Serial.println("Starting audio playback...");
  mp3->begin(buff, output);
  ttsPlaying = true;
  ttsPending = false;
}

void setup() {
  Serial.begin(115200);

  I2COLED.begin(I2C_SDA, I2C_SCL, 400000);
  if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS)) {
    Serial.println("OLED init failed!");
    while (true);
  }

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("Starting up...");
  display.display();

  connectToWiFi();

  if (!aht.begin(&I2COLED)) {
    Serial.println("AHT20 not found!");
    display.clearDisplay();
    display.setCursor(0, 0);
    display.println("AHT20 sensor not found!");
    display.display();
    while (true);
  }

  pinMode(SOUND_PIN, INPUT);
  pinMode(BLUE_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);
  digitalWrite(BLUE_LED, LOW);
  digitalWrite(RED_LED, LOW);
  attachInterrupt(digitalPinToInterrupt(SOUND_PIN), onClap, RISING);

  // Setup audio
  output = new AudioOutputI2S();
  output->SetPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  output->SetGain(0.5); // Set volume (0.0-1.0)

  // Initial weather fetch
  String weatherData = fetchWeatherData();
  
  // Read indoor conditions
  sensors_event_t humidity, temp;
  aht.getEvent(&humidity, &temp);
  
  // Get weather summary from Gemini
  currentWeather = callGeminiAPI(
    String(temp.temperature, 1),
    String(humidity.relative_humidity, 1), 
    weatherData
  );

  Serial.println("Weather summary from Gemini:");
  Serial.println(currentWeather);

  // Display on OLED
  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("Weather Update:");
  display.println(currentWeather);
  display.setCursor(0, 30);
  display.println("In: " + String(temp.temperature, 1) + "C " + 
                  String(humidity.relative_humidity, 1) + "%");
  display.println("Out: " + String(outsideTemp, 1) + "C " + 
                  String(outsideHumidity, 1) + "%");
  display.display();
}

void loop() {
  unsigned long currentTime = millis();
  
  // Handle audio playback
  if (mp3 && ttsPlaying) {
    if (mp3->isRunning()) {
      if (!mp3->loop()) {
        mp3->stop();
        ttsPlaying = false;
      }
    } else {
      ttsPlaying = false;
    }
  } else if (ttsPending) {
    playTTS();
  }
  
  // Check if it's time to evaluate the clap sequence
  if (clapCount > 0 && currentTime - lastClapTime > CLAP_WINDOW) {
    Serial.printf("Clap sequence: %d claps\n", clapCount);

    // Turn off both LEDs first
    digitalWrite(BLUE_LED, LOW);
    digitalWrite(RED_LED, LOW);

    if (clapCount == 1) {
      // One clap: refresh weather
      Serial.println("Refreshing weather (1 clap)");
      
      // Force weather update
      String weatherData = fetchWeatherData();
      
      // Read indoor conditions
      sensors_event_t humidity, temp;
      aht.getEvent(&humidity, &temp);
      
      // Get updated weather summary
      currentWeather = callGeminiAPI(
        String(temp.temperature, 1),
        String(humidity.relative_humidity, 1), 
        weatherData
      );
      
    } else if (clapCount == 2) {
      // Two claps: increase temperature and turn on red LED
      digitalWrite(RED_LED, HIGH);
      tempOffset += 1.0;
      Serial.println("Red LED ON (2 claps) - Increasing temperature");
      
      // Show message on display
      display.clearDisplay();
      display.setCursor(0, 20);
      display.setTextSize(1);
      display.println("Increasing temperature");
      display.println("Offset: +" + String(tempOffset, 1) + "C");
      display.display();
      delay(1500); // Show message for 1.5 seconds
      
    } else if (clapCount == 3) {
      // Three claps: decrease temperature and turn on blue LED
      digitalWrite(BLUE_LED, HIGH);
      tempOffset -= 1.0;
      Serial.println("Blue LED ON (3 claps) - Decreasing temperature");
      
      // Show message on display
      display.clearDisplay();
      display.setCursor(0, 20);
      display.setTextSize(1);
      display.println("Decreasing temperature");
      display.println("Offset: " + String(tempOffset, 1) + "C");
      display.display();
      delay(1500); // Show message for 1.5 seconds
    } else {
      Serial.println("No action for this number of claps.");
    }

    clapCount = 0;
  }

  // Check if it's time to update weather (every 5 minutes)
  if (currentTime - lastWeatherCheck > WEATHER_CHECK_INTERVAL) {
    lastWeatherCheck = currentTime;
    
    // Read indoor conditions
    sensors_event_t humidity, temp;
    aht.getEvent(&humidity, &temp);
    
    // Fetch weather and update summary
    String weatherData = fetchWeatherData();
    currentWeather = callGeminiAPI(
      String(temp.temperature, 1),
      String(humidity.relative_humidity, 1), 
      weatherData
    );
    
    Serial.println("Weather updated: " + currentWeather);
  }

  // Read current temperature and humidity
  sensors_event_t humidity, temp;
  aht.getEvent(&humidity, &temp);

  // Update display
  display.clearDisplay();
  display.setCursor(0, 0);
  display.setTextSize(1);
  
  // Display weather summary at the top
  display.println(currentWeather);
  display.println("");
  
  // Display indoor conditions with any temperature offset applied
  display.println("Indoor:");
  display.print(temp.temperature + tempOffset, 1); // Apply the temperature offset
  display.print("C  ");
  display.print(humidity.relative_humidity, 1);
  display.println("%");
  
  // Display outdoor conditions
  display.println("Outdoor:");
  display.print(outsideTemp, 1);
  display.print("C  ");
  display.print(outsideHumidity, 1);
  display.println("%");
  
  // Display LED status if either is on
  if (digitalRead(RED_LED) == HIGH) {
    display.setCursor(0, 55);
    display.print("Heat mode");
  } else if (digitalRead(BLUE_LED) == HIGH) {
    display.setCursor(0, 55);
    display.print("Cool mode");
  } else if (ttsPlaying) {
    display.setCursor(0, 55);
    display.print("Speaking...");
  }
  
  display.display();
  delay(300);
}