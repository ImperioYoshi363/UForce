#include "plat_wiiu.h"

#include <coreinit/time.h>

int plat_wiiu_esperar_hilo(OSThread *hilo, uint32_t ms)
{
   for (uint32_t t = 0; !OSIsThreadTerminated(hilo); t += 10) {
      if (t >= ms) {
         return -1; // sigue corriendo: no se toca (ni su pila)
      }
      OSSleepTicks(OSMillisecondsToTicks(10));
   }
   int r = 0;
   OSJoinThread(hilo, &r);
   return 0;
}
