// Test-only dependency injection; never installed or included by product builds.
#pragma once
namespace cell::macosTest {void* resolve(const char*)noexcept;}
namespace cell {
class DynamicLibrary {
public:
 bool open(const char*)noexcept{return true;}
 void* getFunction(const char*name)const noexcept{return macosTest::resolve(name);}
};
}
