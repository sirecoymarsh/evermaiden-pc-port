"""File selection for the two source paths and a reversible original-PC installation."""
from argparse import Namespace
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from novel_build import build
from native_install import install, restore
from novel_source import has_port_audio


class Cancelled(Exception):
    pass


def selected(path):
    if not path:
        raise Cancelled()
    return Path(path)


def main():
    root = tk.Tk()
    root.title("에버메이든 · 추가 노벨과 한·일 네이티브 출력")
    root.resizable(False,False)
    pane = ttk.Frame(root,padding=16)
    pane.grid()
    ttk.Label(pane,text="조각을 이어 붙인 꿈 · 무지의 지\n악몽과 구제 · 일본어 음성",font=("맑은 고딕",13,"bold")).grid(sticky="w",pady=(0,8))
    status = tk.StringVar()
    buttons = []
    pool = ThreadPoolExecutor(1)
    future = None

    def folder(title):
        return selected(filedialog.askdirectory(parent=root,title=title))

    def file(title,types):
        return selected(filedialog.askopenfilename(parent=root,title=title,filetypes=types))

    def finish(mode):
        nonlocal future
        if not future.done():
            root.after(150,finish,mode)
            return
        try:
            result = future.result()
            if mode in ("port","rom"):
                messagebox.showinfo("생성 완료",f"‘개인 패치 적용’에서 이 폴더를 선택하세요.\n\n{result}",parent=root)
            else:
                messagebox.showinfo("완료",result or "직전 설치 단계로 복원했습니다.",parent=root)
        except Exception as error:
            messagebox.showerror("추가 노벨 이식",str(error),parent=root)
        finally:
            future = None
            status.set("")
            for button in buttons:
                button.state(["!disabled"])

    def action(mode):
        nonlocal future
        try:
            pc = folder("대상 · Ever Maiden.exe가 있는 원작 PC 한글판 폴더")
            if mode in ("apply","native","restore"):
                if mode=="apply":
                    task,args=install,(pc,folder("생성한 개인 패치 폴더"))
                    prompt="실행 파일과 대본을 백업하고 추가 노벨과 한·일 네이티브 출력을 적용할까요?"
                elif mode=="native":
                    task,args=install,(pc,)
                    prompt="현재 설치에 한·일 네이티브 출력을 적용할까요?"
                else:
                    task,args=restore,(pc,)
                    prompt="직전 설치 단계로 복원할까요?"
                if not messagebox.askyesno("원작 PC판",f"{prompt}\n\n{pc}",parent=root):
                    return
            else:
                opt = Namespace(pc=pc,rom=None,port=None,romfs=None,keys=None,hactool=None,archiver=None,ffmpeg=None)
                if mode=="port":
                    opt.port = folder("자료 원본 · 포팅정보.json이 있는 스위치 기반 PC 포팅판 폴더")
                else:
                    opt.rom = file("소유한 일본판 v0 ROM",[("NSP 또는 압축 파일","*.nsp *.zip *.rar *.7z")])
                    cached = messagebox.askyesnocancel("원본 자료","같은 ROM에서 이미 추출한 RomFS가 있나요?",parent=root)
                    if cached is None:
                        raise Cancelled()
                    if cached:
                        opt.romfs = folder("이미 추출한 RomFS 또는 추출 캐시 폴더")
                    else:
                        opt.keys = file("본인 기기의 키 파일",[("키 파일","*.keys"),("모든 파일","*.*")])
                        opt.hactool = shutil.which("hactool.exe") or file("hactool.exe 선택",[("hactool","hactool.exe")])
                if not has_port_audio(opt.port):
                    opt.ffmpeg = shutil.which("ffmpeg.exe") or file("음성 변환용 ffmpeg.exe",[("FFmpeg","ffmpeg.exe")])
                parent = folder("개인 패치를 생성할 상위 폴더")
                opt.out = parent/"에버메이든 추가 노벨 개인 패치"
                seq=1
                while opt.out.exists():
                    seq+=1
                    opt.out=parent/f"에버메이든 추가 노벨 개인 패치 {seq}"
                task,args=build,(opt,)
            for button in buttons:
                button.state(["disabled"])
            status.set("개인 패치 생성 중…" if mode in ("port","rom") else "원작 PC 대본과 파일을 확인하는 중…")
            future=pool.submit(task,*args)
            root.after(150,finish,mode)
        except Cancelled:
            return

    for label,mode in (("포팅된 PC판에서 추출","port"),("스위치 ROM에서 추출","rom"),
                       ("개인 패치 적용","apply"),("한·일 네이티브 출력 적용","native"),("적용 전으로 복원","restore")):
        button=ttk.Button(pane,text=label,width=34,command=lambda key=mode:action(key))
        button.grid(sticky="ew",pady=3)
        buttons.append(button)
    ttk.Label(pane,textvariable=status).grid(sticky="w",pady=(4,0))
    def close():
        if future is None:
            root.destroy()
        else:
            messagebox.showinfo("추가 노벨 이식","진행 중인 작업을 마치면 닫을 수 있습니다.",parent=root)
    root.protocol("WM_DELETE_WINDOW",close)
    root.mainloop()
    pool.shutdown()
