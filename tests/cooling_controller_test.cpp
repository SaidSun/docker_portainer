#include "../esp8266_exporter/cooling_controller.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static bool near(float a, float b) { return fabsf(a - b) < 0.01f; }

int main() {
  using namespace cooling;
  assert(near(curve(37.5f, HDD_CURVE, 4), 45));
  assert(near(curve(32.5f, AIR_CURVE, 4), 60));
  assert(near(curve(55, HDD_CURVE, 4), 100));
  assert(near(hysteresis(39, 40), 40));
  assert(near(hysteresis(37, 40), 39));

  Controller controller;
  controller.update(3000, 40, 35, true, true, true, false);
  assert(near(controller.hddDemand, 50));
  assert(near(controller.airDemand, 70));
  assert(!controller.failsafe);
  controller.update(33000, 40, 35, true, true, true, false);
  assert(near(controller.duty, 95)); // Decrease is limited to 5 points per 30s.
  controller.update(34000, 45, 35, true, true, true, false);
  assert(near(controller.hddDemand, 70));
  controller.update(35000, 50, 35, true, true, true, false);
  assert(controller.failsafe && near(controller.duty, 100));
  controller.update(36000, 40, 25, true, false, true, false);
  assert(controller.failsafe && near(controller.duty, 100));
  controller.update(37000, 40, 25, false, true, true, false);
  assert(controller.failsafe && near(controller.duty, 100));
  controller.update(38000, 40, 25, true, true, false, false);
  assert(controller.failsafe && near(controller.duty, 100));
  controller.update(39000, 40, 25, true, true, true, true);
  assert(controller.failsafe && near(controller.duty, 100));

  Controller response;
  response.update(3000, 35, 25, true, true, true, false);
  response.update(363000, 35, 25, true, true, true, false);
  assert(near(response.duty, 40));
  response.update(364000, 45, 25, true, true, true, false);
  assert(near(response.duty, 70)); // Faster cooling is applied immediately.
  response.update(365000, 35, 25, true, true, true, false);
  assert(near(response.duty, 70)); // Cooling down is deliberately gradual.
  response.update(366000, 35, 40, true, true, true, false);
  assert(response.failsafe && near(response.duty, 100));

  Controller heating;
  for (uint32_t t = 0; t <= 300000; t += 20000) {
    heating.recordHdd(40.0f + 2.0f * t / 300000.0f, t);
  }
  heating.update(300000, 42, 25, true, true, true, false);
  assert(heating.boost && near(heating.riseCelsius, 2));
  assert(near(heating.hddDemand, 68));
  heating.recordHdd(42, 400000); // Missing data invalidates trend history.
  heating.update(400000, 42, 25, true, true, true, false);
  assert(!heating.boost && isnan(heating.riseCelsius));

  puts("cooling controller tests passed");
}
