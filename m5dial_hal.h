#ifndef M5DIAL_HAL_H
#define M5DIAL_HAL_H

#ifdef TARGET_M5DIAL

#include <Arduino.h>
#include <M5Dial.h>
#include <WiThrottleProtocol.h>

void m5dial_init();
void m5dial_loop();
void m5dial_render_speed(const String& sLocos,
                         const String& sSpeed,
                         const String& sDirection,
                         bool hasLoco,
                         bool foundNextThrottle,
                         const String& sNextThrottleNo,
                         const String& sNextThrottleSpeedAndDirection);
void m5dial_render_array(int numberOfColumns,
                         bool isPassword,
                         bool drawTopLine,
                         bool scrollItems,
                         bool scrollTopLine);
void m5dial_deep_sleep();

#endif  // TARGET_M5DIAL
#endif  // M5DIAL_HAL_H
