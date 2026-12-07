#pragma once

#include <stdint.h>
#include <string>
#include <vector>

struct Station {
  std::string name;
  std::string url;
};

class RadioStorage {
 public:
  void begin();

  // Wi-Fi
  std::string getWifiSsid() const { return wifiSsid_; }
  std::string getWifiPass() const { return wifiPass_; }
  void saveWifi(const std::string &ssid, const std::string &pass);

  // Głośnik Bluetooth
  std::string getBtName() const { return btName_; }
  std::string getBtMac() const { return btMac_; }
  void saveBtTarget(const std::string &name, const std::string &mac);

  // Stan odtwarzacza
  uint8_t getVolume() const { return volume_; }
  void saveVolume(uint8_t vol);

  int getStationIndex() const { return stationIndex_; }
  void saveStationIndex(int idx);

  // Stacje radiowe
  const std::vector<Station> &getStations() const { return stations_; }
  bool addStation(const std::string &name, const std::string &url);
  bool removeStation(int index);
  void resetDefaultStations();

 private:
  void loadStations();
  void persistStations();

  std::string wifiSsid_;
  std::string wifiPass_;
  std::string btName_;
  std::string btMac_;
  uint8_t volume_ = 70;
  int stationIndex_ = 0;
  std::vector<Station> stations_;
};
