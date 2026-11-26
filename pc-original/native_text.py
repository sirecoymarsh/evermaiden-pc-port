"""Encode real Unicode text for the original engine's one- or two-byte display cells."""
from functools import lru_cache


def _decoded(raw, encoding):
    try:
        value = raw.decode(encoding)
    except UnicodeDecodeError:
        return ""
    return value if len(value) == 1 else ""


@lru_cache(maxsize=1)
def native_tables():
    # Keep every existing CP949 byte intact, including modern Hangul and its Hanja.
    decode = {i:chr(i) for i in range(128)}
    extra = {chr(c) for c in range(0xff61,0xffa0)}
    for lead in range(0x81,0xff):
        for trail in range(0x40,0xff):
            raw = bytes((lead,trail))
            char = _decoded(raw,"cp949")
            if char:
                decode[lead*256+trail] = char
            for encoding in ("cp932","shift_jis_2004"):
                char = _decoded(raw,encoding)
                if char and not 0xe000 <= ord(char) <= 0xf8ff:
                    extra.add(char)
    encode = {char:char.encode("cp949") for char in decode.values()}
    missing = sorted(extra-encode.keys(),key=ord)
    # Prioritize high trail bytes. All cells have a Korean DBCS lead byte and no NUL.
    # Leave the script grammar's special ASCII bytes out of extension cells.
    trails = list(range(0x80,0xff))+list(range(0x41,0x5b))+list(range(0x61,0x7b))
    trails += [i for i in range(0x30,0x40)]
    free = (lead*256+trail for trail in trails for lead in range(0x81,0xff)
            if lead*256+trail not in decode)
    for char in missing:
        token = next(free)
        decode[token] = char
        encode[char] = token.to_bytes(2,"big")
    return encode,decode


def encode_native(text):
    table,_ = native_tables()
    try:
        return b"".join(table[c] for c in text)
    except KeyError as error:
        raise ValueError(f"PC용 한·일 문자표에 없는 글자입니다. U+{ord(error.args[0]):04X}") from error


def decode_native(raw):
    _,table = native_tables()
    result=[]
    at=0
    while at<len(raw):
        token=raw[at]
        at+=1
        if token>=0x80:
            if at==len(raw):
                raise ValueError("잘린 PC용 문자입니다.")
            token=(token<<8)|raw[at]
            at+=1
        if token not in table:
            raise ValueError(f"알 수 없는 PC용 문자 번호입니다. {token:04X}")
        result.append(table[token])
    return "".join(result)
