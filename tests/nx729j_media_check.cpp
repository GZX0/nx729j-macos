#include "NxMediaCheck.h"
#include "nx729j_fat_fixture.h"
#include <stdio.h>
using namespace nx_usb::media;
struct Disk:Fixture {
    uint8_t block[16384]{};
    Page read(unsigned lba,unsigned n) {return fill(block,lba,n)?block:nullptr;}
    unsigned run(bool good) {
        Proof proof{};
        Verify test(*this,proof,limit);
        assert(test.run()==good && proof.complete()==good);
        const auto before=calls;
        assert(!test.run() && before==calls && calls==proof.transfers && calls<=14);
        if (good) assert(payload==128 && proof.matched==65536);
        else if (bad && bad!=WrongData && bad<StaleHeader) assert(!payload);
        return calls;
    }
};
int main(int argc,char **argv) {
    if (argc==2) {
        FILE *f=fopen(argv[1],"rb");
        assert(f);
        for (unsigned i=0;i<sample;++i) assert(fgetc(f)==expected(i));
        assert(fgetc(f)==EOF && !ferror(f));
        fclose(f);
    }
    for (unsigned i=0;i<4;++i) for (unsigned unit=1;unit<=128;unit*=2) {
        Disk d{};
        d.mbr=i&1; d.wide=i&2; d.spc=unit;
        d.first=d.wide?65663:255;
        const auto total=d.run(true);
        for (unsigned j=1;j<=total;++j) {
            Disk f{};
            f.wide=d.wide; f.spc=unit; f.mbr=d.mbr; f.first=d.first;
            f.failRead=j;
            assert(f.run(false)==j);
        }
    }
    for (unsigned i=1;i<Fixture::Count;++i) {
        Disk d{};d.bad=Fixture::Failure(i);
        d.run(false);
    }
    Disk tooSmall{};
    Proof proof{};
    assert(!Verify(tooSmall,proof,1024).run() && !tooSmall.calls);
    uint8_t p[512]{};
    unsigned start=0,count=0,type=0;
    Disk part{};
    assert(part.fill(p,0,1));
    assert(Volume::partition(p,part.limit,start,count,type));
    p[462]=1;assert(!Volume::partition(p,part.limit,start,count,type));
    p[462]=0;p[450]=0xee;
    assert(!Volume::partition(p,part.limit,start,count,type));
    p[450]=12;Fixture::set(p+458,0xffffffffu);
    assert(!Volume::partition(p,part.limit,start,count,type));
    Fixture::set(p+458,4096);Fixture::set(p+454,0xfffffff0u);
    assert(!Volume::partition(p,0xffffffffu,start,count,type));
    return 0;
}
