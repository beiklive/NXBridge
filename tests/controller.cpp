// Host only: g++ -std=c++17 -Itests/controller_stubs -Idevice tests/controller.cpp -o /tmp/pad-test
#include "controller.hpp"
#include "step.hpp"
using namespace nxb;

static constexpr Input right{16384,0,0,0,0,60};
static void press(Controller& pad, bool keep=true, bool failRelease=false) {
    mock = {};
    Input observed{};
    mock.sample(0, 7, right.buttons); // Physical controller, already occupied.
    assert(pad.begin(right,0).empty() && pad.active());
    assert(pad.tick(0,observed,keep).empty());
    mock.sample(2, 10, right.buttons);
    assert(pad.tick(8,observed,keep).empty());
    assert(pad.tick(60,observed,keep).empty()); // Readback starts the timer at 8, not 0.
    mock.failNextSet = failRelease;
    assert(pad.tick(68,observed,keep)==(failRelease ? "pad_release" : "ok"));
    assert(!pad.active() && !mock.last.buttons);
    if (failRelease || !keep) mock.checkClosed();
    else assert(!mock.closed && !mock.releases && !mock.detached);
}

int main() {
    Controller pad;
    mock={};
    int edgeCount=0;
    assert(pad.systemButton(1u<<18,[]{ return true; },[&](int duration){
        if (mock.last.buttons) {
            assert(mock.last.buttons==(1u<<18) && duration==110);
            ++edgeCount;
        }
    })=="sent");
    assert(edgeCount==1);
    mock.checkClosed();
    mock={};
    bool valid=true;
    assert(pad.systemButton(1u<<18,[&]{return valid;},[&](int){valid=false;})=="locked");
    mock.checkClosed();
    Input observed{};
    press(pad,false);
    press(pad);
    mock.sample(2,11,0);
    assert(pad.begin(right,108).empty());
    mock.sample(2,11,right.buttons); // Same sample sequence must not acknowledge a new input.
    mock.sample(3,30,right.buttons); // A different controller pressing the same key is ignored.
    assert(pad.tick(108,observed).empty());
    mock.sample(2,12,right.buttons);
    assert(pad.tick(168,observed).empty());
    assert(pad.tick(228,observed)=="ok" && observed.buttons==right.buttons);
    mock.checkClosed();

    press(pad);
    mock.sample(2,11,0);
    assert(pad.begin({0,200,-50,75,-300,50},108).empty());
    mock.sample(2,12,0);
    mock.slots[2].analog_stick_l={200,-50};
    mock.slots[2].analog_stick_r={75,-300};
    assert(pad.tick(108,observed,true).empty());
    assert(pad.tick(158,observed,true)=="ok" && observed.ry==-300);
    assert(!mock.last.analog_stick_l.x && !mock.last.analog_stick_r.y);
    pad.cancel();
    mock.checkClosed();

    press(pad);
    pad.cancel();
    pad.cancel();
    mock.checkClosed();

    for (int failure=0; failure<4; ++failure) {
        press(pad);
        if (failure==0) mock.sample(2,10,0); // Stale neutral.
        if (failure==1) mock.sample(2,11,right.buttons);
        if (failure==2) mock.slots[2].attributes=0;
        if (failure==3) { mock.sample(2,11,0); mock.slots[2].analog_stick_l.x=200; }
        assert(pad.begin(right,108)=="pad_neutral");
        mock.checkClosed();
    }
    press(pad,true,true);
    press(pad);
    mock.sample(2,11,0);
    assert(pad.begin(right,108).empty());
    assert(pad.tick(1060,observed)=="pad_readback");
    mock.checkClosed();

    mock = {};
    assert(pad.begin(right,1).empty());
    mock.failNextSet=true;
    assert(pad.tick(2,observed)=="pad_set");
    mock.checkClosed();
    mock = {};
    assert(pad.begin(right,1).empty());
    assert(pad.tick(2,observed).empty());
    pad.cancel();
    mock.checkClosed();
    mock = {};
    assert(pad.begin(right,1).empty());
    assert(pad.tick(1100,observed)=="pad_timeout");
    mock.checkClosed();

    StepRunner runner;
    Command step;
    step.count=2;
    step.gap=40;
    step.settle=80;
    step.sequence[0]=step.sequence[1]=right;
    mock={};
    runner.start(100);
    assert(runner.tick(pad,step,100,observed).empty());
    mock.sample(2,20,right.buttons);
    assert(runner.tick(pad,step,108,observed).empty());
    assert(runner.tick(pad,step,168,observed)=="input");
    assert(!runner.lastInput(step));
    assert(!pad.active() && !mock.detached);
    mock.sample(2,21,0);
    assert(runner.tick(pad,step,207,observed).empty() && !pad.active());
    assert(runner.tick(pad,step,208,observed).empty() && pad.active());
    mock.sample(2,22,right.buttons);
    assert(runner.tick(pad,step,212,observed).empty());
    assert(runner.tick(pad,step,272,observed)=="input");
    assert(runner.lastInput(step));
    runner.afterDraw(281);
    mock.checkClosed();
    assert(runner.tick(pad,step,351,observed).empty());
    assert(runner.tick(pad,step,352,observed)=="capture" && !runner.active());
    assert(!runner.lastInput(step));
    step.count=1;
    step.settle=0;
    mock={};
    runner.start(0);
    assert(runner.tick(pad,step,0,observed).empty());
    mock.sample(2,10,right.buttons);
    assert(runner.tick(pad,step,8,observed).empty());
    assert(runner.tick(pad,step,68,observed)=="input" && runner.lastInput(step));
    runner.afterDraw(78);
    assert(runner.tick(pad,step,97,observed).empty());
    assert(runner.tick(pad,step,98,observed)=="capture");
    mock={};
    runner.start(0);
    assert(runner.tick(pad,step,0,observed).empty());
    runner.cancel(pad);
    mock.checkClosed();
    assert(!runner.active());
    runner.start(0);
    assert(runner.tick(pad,step,6001,observed)=="step_timeout" && !runner.active());
}
