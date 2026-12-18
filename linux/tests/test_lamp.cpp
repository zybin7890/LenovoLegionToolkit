#include "../src/gui/lamp_device.hpp"
#include <iostream>

#define CHECK(x) do { if (!(x)) { std::cerr << "Failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (false)

int main() {
  using namespace lighting;
  hidraw_devinfo id{};
  id.bustype = BUS_USB;
  id.vendor = 0x048d;
  id.product = static_cast<short>(0xc193);
  CHECK(detail::target(id, "01"));
  CHECK(!detail::target(id, "00"));
  id.product = 0;
  CHECK(!detail::target(id, "01"));
  id.product = static_cast<short>(0xc193);
  id.vendor = 0;
  CHECK(!detail::target(id, "01"));

  std::vector<uint8_t> desc{0x05,0x59,0x09,1,0xa1,1};
  auto field = [&](uint8_t report, uint8_t usage, uint8_t size, uint8_t count) {
    desc.insert(desc.end(), {0x85,report,0x09,usage,0x75,size,0x95,count,0xb1,2});
  };
  field(1,3,8,22);
  field(2,0x21,16,1);
  field(3,0x21,8,28);
  field(4,3,8,2);
  field(4,0x21,16,8);
  field(4,0x54,8,32);
  field(5,0x55,8,9);
  field(6,0x71,8,1);
  desc.push_back(0xc0);
  CHECK(detail::layout(desc) == 29);
  auto wrong = desc;
  wrong[1] = 0x01;
  CHECK(!detail::layout(wrong));
  wrong = desc;
  wrong[3] = 0x06;
  CHECK(!detail::layout(wrong));
  wrong = desc;
  wrong[6+4*10+7] = 4;
  CHECK(!detail::layout(wrong));
  wrong = desc;
  wrong[6+7*10+3] = 0x72;
  CHECK(!detail::layout(wrong));
  wrong = desc;
  wrong[6+8] = 0x91;
  CHECK(!detail::layout(wrong));
  for (size_t n = 0; n < desc.size(); ++n) CHECK(!detail::layout(std::span(desc).first(n)));

  std::array<uint8_t,23> attrs{1,55,1};
  auto store = [](uint8_t* p, unsigned x) {
    for (int i=0; i<4; ++i) p[i]=uint8_t(x >> (i*8));
  };
  store(attrs.data()+3,365000);
  store(attrs.data()+7,275000);
  store(attrs.data()+11,28000);
  store(attrs.data()+15,1);
  store(attrs.data()+19,32200);
  CHECK(detail::matches(attrs));
  for (auto& x : attrs) {
    x ^= 1;
    CHECK(!detail::matches(attrs));
    x ^= 1;
  }

  Lamp lamp{};
  detail::Levels limits{};
  std::array<uint8_t,29> response{3,1,1};
  store(response.data()+3,32000);
  store(response.data()+7,64000);
  response[23]=255;
  response[24]=128;
  response[25]=255;
  response[26]=31;
  response[27]=1;
  response[28]=41;
  CHECK(detail::decode(response,257,lamp,limits));
  CHECK(lamp.id==257 && lamp.x==32000 && lamp.y==64000 && lamp.key==41);
  CHECK(!detail::decode(response,256,lamp,limits));
  std::vector<detail::Levels> levels(311,limits);
  levels[0].programmable=false;
  std::vector<Color> colors(311, Color{255,128,42});
  std::vector<std::array<uint8_t,51>> packets;
  auto send = [&](const auto& report) { packets.push_back(report); return true; };
  CHECK(detail::frame(colors,levels,send));
  CHECK(packets.size()==39);
  CHECK(packets[0][19]==0 && packets[0][22]==31);
  CHECK(packets[0][23]==255 && packets[0][24]==64 && packets[0][25]==42 && packets[0][26]==31);
  for (size_t i=0; i<packets.size(); ++i) {
    const auto& p = packets[i];
    CHECK(p[0]==4 && p[1]==(i==38?7:8) && p[2]==(i==38));
    for (size_t j=0; j<p[1]; ++j)
      CHECK(detail::number(std::span(p).subspan(3+j*2,2))==8*i+j);
  }
  CHECK(packets.back()[17]==0 && packets.back()[18]==0 && packets.back()[50]==0);
  CHECK(detail::frame(colors,levels,send) && packets.size()==78);
  int attempts=0;
  CHECK(!detail::frame(colors,levels,[&](auto&){ return ++attempts<2; }) && attempts==2);
  colors.pop_back();
  CHECK(!detail::frame(colors,levels,send) && packets.size()==78);
  Device disconnected;
  CHECK(!disconnected.send(colors));
  disconnected.close();
  disconnected.close();
}
