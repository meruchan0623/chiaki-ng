"""Compile the production controller report functions against a recording HID sink."""
from pathlib import Path
import subprocess, tempfile
root=Path(__file__).resolve().parents[3]
s=(root/'gui/src/controllermanager.cpp').read_text()
struct=s[s.index('typedef struct'):s.index('static QSet<QString>')]
def method(name):
 start=s.index('void Controller::'+name+'(')
 end=s.index('\n}\n',start)+3
 return s[start:end]
code='''#include <cstdint>
#include <cstring>
#include <cassert>
#include <iostream>
using Uint8=uint8_t;
#define CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER 1
#define SDL_zero(x) memset(&(x),0,sizeof(x))
'''+struct+'''
DS5EffectsState_t last{}; int writes=0;
int SDL_GameControllerSendEffect(void*,const void* data,size_t size) { assert(size==sizeof(last)); memcpy(&last,data,size); ++writes; return 0; }
struct Manager { uint8_t GetDualSenseIntensity(){return 0x62;} } manager_value;
struct Controller {
 void *controller=this; bool native_haptics=false,is_dualsense=true,is_dualsense_edge=false;
 uint16_t firmware_version=0x224; Manager *manager=&manager_value;
 void SetDualSenseRumble(uint8_t,uint8_t); void SetNativeHaptics(bool);
};
'''+method('SetDualSenseRumble')+method('SetNativeHaptics')+'''
int main(){
 Controller c;
 c.SetDualSenseRumble(80,20); assert(last.ucRumbleLeft==80 && last.ucRumbleRight==20);
 assert(last.ucEnableBits1==2 && last.ucEnableBits3==4);
 c.SetDualSenseRumble(0,0); assert(last.ucEnableBits1==0 && last.ucEnableBits3==0);
 c.SetNativeHaptics(true); int before=writes;
 c.SetDualSenseRumble(255,255); c.SetDualSenseRumble(0,0); assert(writes==before);
 c.SetNativeHaptics(false); c.firmware_version=0x200; c.SetDualSenseRumble(80,20);
 assert(last.ucRumbleLeft==40 && last.ucRumbleRight==10 && last.ucEnableBits1==3);
 c.SetDualSenseRumble(0,0); assert(last.ucEnableBits1==0 && last.ucEnableBits3==0);
 std::cout<<"PASS: legacy/improved rumble, stop restores waveform mode, native mode rejects rumble overwrites\\n";
}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'test.cpp';p.write_text(code);exe=Path(d)/'test'
 subprocess.run(['clang++','-std=c++17',str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
