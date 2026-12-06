"""Group retirement leaves the ordinary optional native switches intact."""
import subprocess
import pytest
from test_refer_dialog_runtime import SOURCE
from test_sip_registration_transport import conditional_body


@pytest.mark.parametrize("enabled", [False, True])
def test_group_switch_is_retired_and_native_call_switches_remain_borrowed(tmp_path, enabled):
    header = (SOURCE / "voip_stack.h").read_text()
    start = header.index("  // Optional switch-platform registration.")
    methods = conditional_body(header, start)
    start = header.index("class VoipStackExtensionText :")
    extension = header[start:header.index("\n};", start) + 3]
    code = r'''
#include <cassert>
#include <type_traits>
#include <utility>
#include <string>
namespace switch_ {struct Switch{unsigned callbacks=0;template<class F>void add_on_state_callback(F){++callbacks;}};}
namespace text {struct Text{virtual ~Text()=default;void call(const std::string&v){control(v);}protected:virtual void control(const std::string&)=0;};}
template<class T>struct Parented{T *parent_=nullptr;void set_parent(T*p){parent_=p;}};
struct Phone {
 std::string extension;
 void set_extension(const std::string&v){extension=v;}
#ifdef USE_SWITCH
METHODS
 switch_::Switch *auto_answer_switch_=nullptr,*dnd_switch_=nullptr;
#endif
};
using VoipStack=Phone;
#ifdef USE_TEXT
EXTENSION
#endif
template<class T,class=void>struct HasGetter:std::false_type{};
template<class T>struct HasGetter<T,std::void_t<decltype(std::declval<const T&>().get_conference_ring_switch())>>:std::true_type{};
int main(){
#ifdef USE_SWITCH
 static_assert(!HasGetter<Phone>::value);Phone p;
 switch_::Switch automatic,dnd;
 p.register_auto_answer_switch(&automatic);p.register_dnd_switch(&dnd);
 assert(p.auto_answer_switch_==&automatic&&p.dnd_switch_==&dnd);
 VoipStackExtensionText extension;extension.set_parent(&p);extension.call("305");
 assert(p.extension=="305");
#else
 static_assert(!HasGetter<Phone>::value);
#endif
}
'''.replace("METHODS", methods).replace("EXTENSION", extension)
    source = tmp_path / "switch.cpp"
    source.write_text(code)
    binary = tmp_path / "switch"
    built = subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", *(["-DUSE_SWITCH", "-DUSE_TEXT"] if enabled else []),
        str(source), "-o", str(binary)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stderr
