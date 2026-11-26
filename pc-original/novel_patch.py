"""Standalone installer for the Switch-exclusive Ever Maiden novel."""
import argparse
from pathlib import Path
import sys

from novel_build import build
from native_install import install, restore


def main(argv=None):
    parser = argparse.ArgumentParser(description="《조각을 이어 붙인 꿈》, 《무지의 지》와 《악몽과 구제》의 음성을 원작 PC판에 이식합니다.")
    actions = parser.add_subparsers(dest="action")
    create = actions.add_parser("build",help="두 소유자 입력에서 개인용 추가 노벨 패치 생성")
    create.add_argument("--pc",required=True,type=Path,help="원작 PC 한글판 설치 폴더")
    create.add_argument("--out",required=True,type=Path,help="새 개인용 패치 폴더")
    source = create.add_mutually_exclusive_group(required=True)
    source.add_argument("--rom",type=Path,help="일본판 v0 NSP 또는 NSP가 든 ZIP·RAR·7z")
    source.add_argument("--port",type=Path,help="evermaiden.exe와 포팅정보.json이 있는 포팅판 폴더")
    create.add_argument("--romfs",type=Path,help="ROM 입력에서 재사용할 원본 RomFS")
    create.add_argument("--keys",type=Path,help="ROM을 처음 추출할 때 쓰는 본인 기기의 키 파일")
    create.add_argument("--hactool",type=Path,help="ROM 최초 추출에 쓰는 hactool.exe")
    create.add_argument("--archiver",type=Path,help="RAR·7z 입력용 7z.exe 또는 tar.exe")
    create.add_argument("--ffmpeg",type=Path,help="ffmpeg.exe 경로. 포팅판은 기본적으로 자체 음성 DLL 사용")
    apply = actions.add_parser("apply",help="개인용 추가 노벨과 한·일 네이티브 출력 적용")
    apply.add_argument("--pc",required=True,type=Path)
    apply.add_argument("--patch",required=True,type=Path)
    display = actions.add_parser("native",help="현재 원작 PC판에 한·일 네이티브 출력만 적용")
    display.add_argument("--pc",required=True,type=Path)
    undo = actions.add_parser("restore",help="직전 설치 단계의 실행 파일·대본·추가 자료 복원")
    undo.add_argument("--pc",required=True,type=Path)
    args = parser.parse_args(argv)
    if args.action=="build":
        print(build(args))
    elif args.action=="apply":
        print(install(args.pc,args.patch))
    elif args.action=="native":
        print(install(args.pc))
    elif args.action=="restore":
        restore(args.pc)
        print("직전 설치 단계로 복원했습니다.")
    else:
        from novel_setup import main as window
        window()


if __name__=="__main__":
    try:
        main()
    except (ValueError,OSError,ImportError,RuntimeError) as exc:
        print(str(exc),file=sys.stderr)
        raise SystemExit(1)
