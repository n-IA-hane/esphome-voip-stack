"""Configured MCU headers own their feature gates and one cross-TU signal ABI."""

import json
import os
from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize('features', [False, True])
def test_header_first_loads_features_and_preserves_signal_abi(tmp_path, features):
    core = tmp_path / 'esphome/core'
    core.mkdir(parents=True)
    (core / 'defines.h').write_text('#pragma once\n' + (
        '#define USE_ESPHOME_VOIP_STACK_SPEAKER\n#define USE_ESPHOME_VOIP_PCM_TX_CONVERSION\n'
        '#define USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES\n#define USE_ESPHOME_VOIP_PAGING\n' if features else ''))
    # Only the ESP heap boundary is declared. The converter, DSP interface,
    # feature gates and SipSignal declaration are the production headers.
    (core / 'helpers.h').write_text('''#pragma once
#include <cstddef>
namespace esphome { template<class T> struct RAMAllocator {
 T *allocate(size_t); void deallocate(T *, size_t);
}; }
''')
    converter = tmp_path / 'converter.cpp'
    converter.write_text('''
#include "esphome/components/voip_stack/pcm_receive_converter.h"
#include "esphome/core/defines.h"
#if defined(USE_ESPHOME_VOIP_STACK_SPEAKER) || defined(USE_ESPHOME_VOIP_PCM_TX_CONVERSION)
static_assert(sizeof(esphome::voip_stack::PcmReceiveConverter)>0);
#endif
''')
    library = Path(os.environ['ESP_AUDIO_LIBS_SOURCE'])
    flags = ['g++', '-std=c++20', '-DUSE_ESP32', '-I', str(tmp_path), '-I', str(ROOT),
             '-I', str(library / 'include')]
    parsed = subprocess.run([*flags, '-fsyntax-only', str(converter)], capture_output=True, text=True)
    assert parsed.returncode == 0, parsed.stderr

    late = tmp_path / 'late.cpp'
    late.write_text('''
#include "esphome/components/voip_stack/sip_types.h"
#include "esphome/core/defines.h"
#include <type_traits>
using esphome::voip_stack::SipSignal;
template<class T,class=void>struct Paging:std::false_type{};
template<class T>struct Paging<T,std::void_t<decltype(T::paging_auto_answer),decltype(T::paging_manual_answer)>>:std::true_type{};
template<class T>bool flags(const T&s){
 if constexpr(Paging<T>::value)return s.paging_auto_answer&&!s.paging_manual_answer&&s.ringtone_url==nullptr;
 return true;
}
extern "C" unsigned late_size(){return sizeof(SipSignal);}
extern "C" unsigned late_offset(){return offsetof(SipSignal,call_id);}
extern "C" bool late_paging(){return Paging<SipSignal>::value;}
extern "C" bool consume(SipSignal s){return s.status_code==200&&s.call_id=="same-call"&&s.from_registered_account&&flags(s);}
''')
    early = tmp_path / 'early.cpp'
    early.write_text('''
#include "esphome/core/defines.h"
#include "esphome/components/voip_stack/sip_types.h"
using esphome::voip_stack::SipSignal;
extern "C" bool consume(SipSignal);
extern "C" unsigned early_size(){return sizeof(SipSignal);}
extern "C" unsigned early_offset(){return offsetof(SipSignal,call_id);}
extern "C" bool send_signal(){SipSignal s;s.status_code=200;s.call_id="same-call";s.from_registered_account=true;
#ifdef USE_ESPHOME_VOIP_PAGING
 s.paging_auto_answer=true;s.paging_manual_answer=false;
#endif
 return consume(std::move(s));}
''')
    main = tmp_path / 'main.cpp'
    main.write_text('''
#include <cstdio>
extern "C" unsigned late_size(),early_size(),late_offset(),early_offset();
extern "C" bool late_paging(),send_signal();
int main(){
 std::printf("{\\\"late_size\\\":%u,\\\"early_size\\\":%u,\\\"late_offset\\\":%u,\\\"early_offset\\\":%u,\\\"paging\\\":%d}\\n",
  late_size(),early_size(),late_offset(),early_offset(),late_paging());
 if(late_size()!=early_size()||late_offset()!=early_offset()||late_paging()!=EXPECTED_PAGING)return 1;
 return send_signal()?0:2;
}
'''.replace('EXPECTED_PAGING', 'true' if features else 'false'))
    binary = tmp_path / 'signal_abi'
    built = subprocess.run([*flags, str(late), str(early), str(main), '-o', str(binary)],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stdout + result.stderr
    measured = json.loads(result.stdout)
    assert measured['late_size'] == measured['early_size']
    assert measured['late_offset'] == measured['early_offset']
    assert bool(measured['paging']) is features
