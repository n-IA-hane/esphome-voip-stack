"""Provider snapshots cannot partially replace manual or another owner's data."""
from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_provider_validation_capacity_metadata_and_manual_contacts(tmp_path):
    source = tmp_path / "atomic.cpp"
    source.write_text(r'''
#include "esphome/components/voip_stack/phonebook.h"
#include <cassert>
using namespace esphome::voip_stack;
ContactEntry row(const char*id,const char*name,const char*route){
 ContactEntry e;e.id=id;e.name=name;e.route=route;return e;
}
int main(){
 Phonebook book;int ldap,other,ha;
 auto manual=row("manual-id","Manual","100");
 assert(book.add_entry(manual)==AddResult::Added);
 auto old=row("old-id","Old","101");old.kind=ContactKind::ESP;old.auto_blf=true;old.account_id="ha";
 assert(book.replace_directory(&ldap,{old})==DirectoryCommitResult::APPLIED);
 assert(book.select("old-id"));
 auto renamed=old;renamed.name="Renamed";
 assert(book.replace_directory(&ldap,{renamed})==DirectoryCommitResult::APPLIED);
 assert(book.current_name()=="Renamed"&&book.current()->stable_id()=="old-id");
 assert(book.replace_directory(&ldap,{renamed})==DirectoryCommitResult::UNCHANGED);
 auto invalid=renamed;invalid.name="bad\nname";
 assert(book.replace_directory(&ldap,{renamed,invalid})==DirectoryCommitResult::INVALID);
 assert(book.size()==2&&book.current_name()=="Renamed");
 auto duplicate=renamed;duplicate.route="102";
 assert(book.replace_directory(&ldap,{renamed,duplicate})==DirectoryCommitResult::INVALID);
 assert(book.replace_directory(&other,{renamed})==DirectoryCommitResult::CONFLICT);
 assert(book.size()==2&&book.current_name()=="Renamed");
 auto shadow=row("different-id","Manual","103");
 assert(book.replace_directory(&ldap,{renamed,shadow})==DirectoryCommitResult::APPLIED);
 assert(!book.find("Manual")&&!book.select("Manual"));
 assert(book.find_id("manual-id")->route=="100"&&book.find_id("manual-id")->origin==ContactOrigin::MANUAL);
 assert(book.replace_directory(&ldap,{renamed})==DirectoryCommitResult::APPLIED);
 auto managed=row("ha-id","Managed","104");
 assert(book.replace_directory(&ha,{managed})==DirectoryCommitResult::APPLIED);
 assert(book.replace_directory(&ha,{})==DirectoryCommitResult::APPLIED);
 assert(book.size()==2&&book.find("Manual")&&book.find_id("old-id"));
 std::vector<ContactEntry> too_many;
 for(unsigned i=0;i<64;++i){auto n=std::to_string(i);ContactEntry e;e.id="capacity-"+n;e.name="Capacity"+n;e.route="route-"+n;too_many.push_back(e);}
 assert(book.replace_directory(&ldap,too_many)==DirectoryCommitResult::CAPACITY);
 assert(book.size()==2&&book.current_name()=="Renamed");
 // A metadata-only change must be visible to the existing BLF observer.
 renamed.auto_blf=false;
 assert(book.replace_directory(&ldap,{renamed})==DirectoryCommitResult::APPLIED);
 assert(!book.find_id("old-id")->auto_blf);
 assert(book.replace_directory(&ldap,{})==DirectoryCommitResult::APPLIED);
 assert(book.size()==1&&book.find("Manual"));
 auto updated=*book.find_id("manual-id");updated.id="alias";updated.kind=ContactKind::CONTACT;updated.account_id="office";updated.auto_blf=true;
 assert(book.add_entry(updated)==AddResult::EndpointReplaced);
 assert(book.find_id("alias")->auto_blf&&book.find_id("alias")->account_id=="office");
 assert(book.add_entry(updated)==AddResult::Noop);
 auto invalid_metadata=updated;invalid_metadata.id="bad\nname";assert(book.add_entry(invalid_metadata)==AddResult::Rejected);
 assert(book.find_id("alias"));
#ifdef USE_LDAP_DIRECTORY_QUICK_DIAL
 auto first=row("first","Office A","sip:123@office.example");
 first.kind=ContactKind::CONTACT;first.quick_dial_position=1;first.account_id="ha";
 auto other_key=first;other_key.id="second";other_key.quick_dial_position=2;
 assert(book.replace_directory(&ldap,{first,other_key})==DirectoryCommitResult::APPLIED);
 assert(book.find_id("first","ha")&&book.find_id("second","ha")&&!book.find_id(first.route,"ha"));
 auto collision=other_key;collision.id=first.id;
 assert(book.replace_directory(&ldap,{first,collision})==DirectoryCommitResult::INVALID);
 collision=other_key;collision.quick_dial_position=0;
 assert(book.replace_directory(&ldap,{first,collision})==DirectoryCommitResult::INVALID);
 collision=other_key;collision.kind=ContactKind::SIP_ACCOUNT;
 assert(book.replace_directory(&ldap,{first,collision})==DirectoryCommitResult::INVALID);
 assert(book.replace_directory(&ldap,{})==DirectoryCommitResult::APPLIED);
 auto local=row("local","Saved office","sip:123@office.example");
 assert(book.add_entry(local)==AddResult::Added);
 assert(book.replace_directory(&ldap,{first,other_key})==DirectoryCommitResult::UNCHANGED);
 assert(!book.find_id("first","ha")&&!book.find_id("second","ha")&&book.find_id("local"));
#endif
}
''')
    binary = tmp_path / "atomic"
    built = subprocess.run(["g++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-DUSE_ESP32", "-DUSE_ESPHOME_VOIP_DIRECTORY",
        "-DUSE_ESPHOME_VOIP_CONTACT_METADATA", "-DUSE_LDAP_DIRECTORY_QUICK_DIAL",
        "-I", str(ROOT), str(source), "-o", str(binary)],
        capture_output=True, text=True, timeout=30)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stdout + result.stderr


@pytest.mark.parametrize("external", [False, True], ids=["internal", "signaling-psram"])
def test_contact_photo_and_categories_are_phonebook_content(tmp_path, external):
    source = tmp_path / "photo.cpp"
    source.write_text(r'''
#include "esphome/components/voip_stack/phonebook.h"
#include <cassert>
using namespace esphome::voip_stack;
int main(){
 Phonebook book;int ldap;
 ContactEntry alice;alice.id="alice";alice.name="Alice Example";alice.route="sip:alice@192.0.2.4";
 alice.photo_url="http://192.0.2.10:8123/api/voip_stack/contact_photo/tok/a.jpg";alice.categories="Family\nKids";
 assert(book.replace_directory(&ldap,{alice})==DirectoryCommitResult::APPLIED);
 assert(book.replace_directory(&ldap,{alice})==DirectoryCommitResult::UNCHANGED);
 // A new photo or category is a phonebook change, so on_phonebook_update fires.
 auto pictured=alice;pictured.photo_url="http://192.0.2.10:8123/api/voip_stack/contact_photo/tok/b.jpg";
 assert(book.replace_directory(&ldap,{pictured})==DirectoryCommitResult::APPLIED);
 assert(book.find_id("alice")->photo_url==pictured.photo_url);
 auto moved=pictured;moved.categories="Family";
 assert(book.replace_directory(&ldap,{moved})==DirectoryCommitResult::APPLIED);
 assert(!contact_has_category(*book.find_id("alice"),"Kids"));
 assert(contact_has_category(pictured,"Kids")&&contact_has_category(pictured,"Family"));
 for(const char *other:{"kids","Kid","Kidsroom","","Family\nKids","amily"})assert(!contact_has_category(pictured,other));
 ContactEntry plain;assert(!contact_has_category(plain,"Kids")&&!contact_has_category(plain,""));
 ContactEntry manual;manual.id="bob";manual.name="Bob Example";manual.route="100";
 assert(book.add_entry(manual)==AddResult::Added);
 auto photographed=manual;photographed.endpoint_type=ContactEndpointType::SIP;photographed.ip="192.0.2.5";photographed.port=5060;photographed.photo_url="https://example.test/b.jpg";
 assert(book.add_entry(photographed)==AddResult::Upgraded);
 assert(book.find_id("bob")->photo_url=="https://example.test/b.jpg");
 // Direct calls and standalone LDAP use the same lookup without a registrar.
 auto direct=[](const ContactEntry&){return std::string_view("direct");};
 auto peer=[&](std::string_view uri){return book.find_peer(uri,"direct",direct);};
 assert(peer("sip:%61lice@192.0.2.4:5060;transport=tcp")==book.find_id("alice"));
 assert(!peer("sip:alice@other.example")&&!peer("sip:alice@192.0.2.4:5070"));
 assert(!peer("sip:Alice%20Example@192.0.2.4")&&!peer("sip:bad%00user@192.0.2.4"));
 assert(!book.find_peer(alice.route,"office",direct));
 moved.number="0042";moved.other_numbers="+3906123456\n000123";
 assert(book.replace_directory(&ldap,{moved})==DirectoryCommitResult::APPLIED);
 assert(peer("sip:0042@pbx.example")==book.find_id("alice")&&!peer("sip:42@pbx.example"));
 assert(peer("sip:%2B3906123456@provider.example")==book.find_id("alice"));
 assert(!peer("sip:3906123456@provider.example")&&!peer("sip:0123@provider.example"));
 moved.other_numbers.clear();
 assert(book.replace_directory(&ldap,{moved})==DirectoryCommitResult::APPLIED);
 assert(!peer("sip:%2B3906123456@provider.example"));
 auto duplicate=moved;duplicate.id="duplicate";duplicate.route="sip:%61lice@192.0.2.4:5060";
 assert(book.replace_directory(&ldap,{moved,duplicate})==DirectoryCommitResult::APPLIED);
 assert(!peer(alice.route)&&!peer("sip:0042@pbx.example"));
}
''')
    helper = tmp_path / "esphome/core/helpers.h"
    helper.parent.mkdir(parents=True)
    # Host stand-in for ESPHome's allocator behind the PSRAM text wrapper.
    helper.write_text("""#pragma once
#include <cstdlib>
namespace esphome { template<class T>struct RAMAllocator {
 using value_type=T; enum { ALLOC_EXTERNAL=1 }; unsigned flags;
 explicit RAMAllocator(unsigned value=0):flags(value){}
 T*allocate(size_t n){return static_cast<T*>(std::malloc(n*sizeof(T)));}
 void deallocate(T*p,size_t){std::free(p);}
}; }
""")
    binary = tmp_path / "photo"
    built = subprocess.run(["g++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-DUSE_ESP32", "-DUSE_ESPHOME_VOIP_DIRECTORY",
        "-DUSE_ESPHOME_VOIP_CONTACT_METADATA", "-DUSE_ESPHOME_VOIP_CONTACT_PHOTO",
        *(["-DUSE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM"] if external else []), "-I", str(tmp_path), "-I", str(ROOT),
        str(source),
        "-o", str(binary)], capture_output=True, text=True, timeout=30)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stdout + result.stderr
