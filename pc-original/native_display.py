"""Link this supported Ever Maiden PC executable's text consumers to its Unicode renderer."""
import hashlib
import struct

from pc_format import PC_EXE_HASH
from pc_native import native_executable

KOREAN_EXE = "5298f6b0f1fb2c01ad1fc16e1cf9ce39fadbfa7e6444c11facf1101c05d76700"
MIXED_EXE = "0060edb9b24baaf3c6d2120862d787bdae1cffd8ac72461753575e241103d56e"
FONT_IMPORTS = (
    ("EverGlyph",0x4c8048,(0x4605ee,0x46065c,0x46d7ee,0x46d826,0x46d8ef,0x46dade,
                           0x46db15,0x46dc58,0x46ddd6,0x46de0e,0x46e5a6,0x4beb1b)),
    ("EverDraw",0x4c8320,(0x467671,0x467a71,0x4bea9d)),
    ("EverTextOut",0x4c8050,(0x4676ce,0x467a47,0x46e146,0x46e3cb,0x4beb3f)),
    ("EverExtent",0x4c800c,(0x46e0c7,0x46e344,0x4beb4b)),
)


def align(value,alignment):
    return (value+alignment-1)//alignment*alignment


def display_executable(path):
    data=path.read_bytes()
    if hashlib.sha256(data).hexdigest()==PC_EXE_HASH:
        data,_=native_executable(path)
    if hashlib.sha256(data).hexdigest()!=KOREAN_EXE:
        raise ValueError("지원하는 에버메이든 PC판 한글 실행 파일이 아닙니다.")
    out=bytearray(data)
    pe=struct.unpack_from("<I",data,0x3c)[0]
    optional=pe+24
    headers=optional+struct.unpack_from("<H",data,pe+20)[0]
    count=struct.unpack_from("<H",data,pe+6)[0]
    entry=headers+count*40
    image_base=struct.unpack_from("<I",data,optional+28)[0]
    section_align,file_align=struct.unpack_from("<II",data,optional+32)
    image_size=struct.unpack_from("<I",data,optional+56)[0]
    if count!=4 or image_base!=0x400000 or any(data[entry:entry+40]):
        raise ValueError("에버메이든 PC판 PE 머리 구조가 다릅니다.")
    old_rva,old_size=struct.unpack_from("<II",data,optional+104)
    rdata=headers+40
    rdata_rva,_,rdata_raw=struct.unpack_from("<III",data,rdata+12)
    old_raw=rdata_raw+old_rva-rdata_rva
    descriptors=data[old_raw:old_raw+old_size]
    if old_size!=200 or descriptors[-20:]!=bytes(20):
        raise ValueError("에버메이든 PC판의 원래 DLL 목록 구조가 다릅니다.")
    # Ordinary loader imports live in a data-only section. All original imports stay available.
    rva=align(image_size,section_align)
    section=bytearray(descriptors[:-20]+bytes(40))
    directory_size=len(section)
    def append(blob):
        offset=len(section)
        section.extend(blob)
        return rva+offset
    library=append(b"EverMaidenText.dll\0")
    names=[]
    for name,_,_ in FONT_IMPORTS:
        if len(section)%2:
            section.append(0)
        names.append(append(b"\0\0"+name.encode("ascii")+b"\0"))
    section.extend(bytes(-len(section)%4))
    thunks=struct.pack("<5I",*names,0)
    lookup=append(thunks)
    addresses=append(thunks)
    struct.pack_into("<5I",section,old_size-20,lookup,0,0,library,addresses)
    for i,(_,old,sites) in enumerate(FONT_IMPORTS):
        for va in sites:
            at=va-0x400c00
            if struct.unpack_from("<I",data,at)[0]!=old:
                raise ValueError("원작 PC판의 글자 그리기 호출 위치가 다릅니다.")
            struct.pack_into("<I",out,at,image_base+addresses+4*i)
    raw=align(len(out),file_align)
    padded=align(len(section),file_align)
    struct.pack_into("<8s6I2HI",out,entry,b".emtext",len(section),rva,padded,raw,0,0,0,0,0xc0000040)
    struct.pack_into("<H",out,pe+6,count+1)
    struct.pack_into("<I",out,optional+8,struct.unpack_from("<I",data,optional+8)[0]+padded)
    struct.pack_into("<I",out,optional+56,align(rva+len(section),section_align))
    struct.pack_into("<I",out,optional+64,0)
    struct.pack_into("<II",out,optional+104,rva,directory_size)
    out.extend(bytes(raw-len(out)))
    out.extend(section)
    out.extend(bytes(padded-len(section)))
    return bytes(out)
