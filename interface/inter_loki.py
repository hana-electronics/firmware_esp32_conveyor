"""Inter Loki: interface do PC para o controlador de relés (ESP32, Ethernet ou Wi-Fi) pela serial USB.

Abas:
  Painel    modo (automático/manual), chave PULSA, rede, firmware e acionamento dos 4 relés
  Rede      lê e grava na ESP32 a configuração de rede (Ethernet ou Wi-Fi com busca de redes,
            DHCP/IP fixo, hostname, ID do dispositivo, token)
  Monitor   monitor serial: tudo que a ESP32 escreve e envio manual de comandos
  Firmware  compila e grava o firmware (PlatformIO) na ESP32 pela USB

Protocolo: uma linha JSON por mensagem, nos dois sentidos (ver README.md do firmware).
Linhas que não são JSON (log "[ETH] ...", boot) aparecem só no monitor.

Requisitos: pip install pyserial
            PlatformIO (extensão do VS Code ou "pip install platformio") para gravar o firmware
Uso:        python inter_loki.py
"""

import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import tkinter as tk
import webbrowser
from datetime import datetime
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

import serial
import serial.tools.list_ports

if getattr(sys, "frozen", False):            # executável (PyInstaller)
    PASTA = Path(sys.executable).parent       # o .exe fica em Firmware/interface/
    RECURSOS = Path(sys._MEIPASS)             # arquivos embutidos no .exe
else:
    PASTA = RECURSOS = Path(__file__).parent
PROJETO = PASTA.parent                        # projeto PlatformIO (platformio.ini)
LOGO = RECURSOS / "Hana-Electronics_logo.png"
ICONE = RECURSOS / "icone.ico"
BAUD = 115200
N_RELES = 4
PULSO_MAX_MS = 60000
INTERVALO_STATUS_MS = 2000
# VIDs dos conversores USB-serial comuns em placas ESP32 (CP210x, CH340/CH9102, FTDI, USB nativo Espressif)
VIDS_ESP32 = {0x10C4, 0x1A86, 0x0403, 0x303A}
AMARELO = "#b36b00"
VERMELHO = "#c62828"
VERDE = "#2e7d32"
CINZA = "#808080"


# ==================================================================== serial / ferramentas

def abrir_serial(porta, timeout):
    """Abre a porta com DTR/RTS desligados: na ESP32 eles ligam EN/IO0 e resetariam a placa."""
    s = serial.Serial(None, BAUD, timeout=timeout)
    s.port = porta
    s.dtr = False
    s.rts = False
    s.open()
    return s


class LeitorSerial(threading.Thread):
    """Lê linhas da serial e as coloca numa fila para a interface (JSON vira dict)."""

    def __init__(self, porta, fila):
        super().__init__(daemon=True)
        self.fila = fila
        self.ativo = True
        self.serial = abrir_serial(porta, 0.2)
        self.trava_escrita = threading.Lock()

    def run(self):
        buffer = b""
        while self.ativo:
            try:
                buffer += self.serial.read(self.serial.in_waiting or 1)
            except (serial.SerialException, OSError, TypeError) as e:
                if self.ativo:               # erro real; se fechamos de propósito, só sai
                    self.ativo = False
                    self.fila.put({"type": "_falha", "msg": str(e)})
                break
            while b"\n" in buffer:
                linha, buffer = buffer.split(b"\n", 1)
                texto = linha.decode(errors="replace").rstrip("\r")
                if not texto.strip():
                    continue
                msg = None
                if texto.startswith("{"):
                    try:
                        msg = json.loads(texto)
                    except ValueError:
                        msg = None
                self.fila.put({"type": "_serial", "dir": "rx", "texto": texto,
                               "tipo_msg": msg.get("type") if isinstance(msg, dict) else None})
                if isinstance(msg, dict):
                    self.fila.put(msg)

    def enviar(self, texto, mostrar=None):
        """Envia uma linha. 'mostrar' substitui o texto exibido no monitor (ex.: token mascarado)."""
        with self.trava_escrita:
            self.serial.write(texto.encode() + b"\n")
        self.fila.put({"type": "_serial", "dir": "tx", "texto": mostrar or texto,
                       "tipo_msg": "_poll" if '"cmd":"status"' in texto else None})

    def fechar(self):
        self.ativo = False
        try:
            self.serial.cancel_read()        # destrava o read() da thread
        except (serial.SerialException, OSError, AttributeError):
            pass
        if self.is_alive() and threading.current_thread() is not self:
            self.join(timeout=1)
        self.serial.close()


def achar_pio():
    """Caminho do executável do PlatformIO (PATH ou instalação da extensão do VS Code)."""
    candidatos = [shutil.which("pio"), shutil.which("platformio"),
                  str(Path.home() / ".platformio" / "penv" / "Scripts" / "pio.exe"),
                  str(Path.home() / ".platformio" / "penv" / "bin" / "pio")]
    return next((c for c in candidatos if c and os.path.isfile(c)), None)


def versao_do_firmware():
    """Lê FIRMWARE_VERSION de include/config.h (versão que será gravada)."""
    try:
        texto = (PROJETO / "include" / "config.h").read_text(encoding="utf-8", errors="replace")
    except OSError:
        return None
    m = re.search(r'#define\s+FIRMWARE_VERSION\s+"([^"]+)"', texto)
    return m.group(1) if m else None


def ip_valido(texto):
    partes = texto.strip().split(".")
    return len(partes) == 4 and all(p.isdigit() and 0 <= int(p) <= 255 for p in partes)


# ==================================================================== aplicação

class App(tk.Tk):
    MAX_LINHAS_MONITOR = 3000

    def __init__(self):
        super().__init__()
        self.title("Inter Loki")
        self.geometry("900x720")
        self.minsize(760, 600)

        self.fila = queue.Queue()
        self.leitor = None
        self.firmware_ok = False
        self.ocupado = False                # gravando firmware
        self.prox_id = 1
        self.pendentes = {}                 # id -> descrição do comando enviado
        self.modo = None                    # "auto" / "manual"
        self.reles = [False] * N_RELES
        self.ip_atual = None

        self.aplicar_icone()
        self.montar_cabecalho()
        self.montar_conexao()
        abas = ttk.Notebook(self)
        abas.pack(fill="both", expand=True, padx=10, pady=5)
        self.aba_painel = ttk.Frame(abas, padding=8)
        self.aba_rede = ttk.Frame(abas, padding=8)
        self.aba_monitor = ttk.Frame(abas, padding=8)
        self.aba_firmware = ttk.Frame(abas, padding=8)
        abas.add(self.aba_painel, text="  Painel  ")
        abas.add(self.aba_rede, text="  Rede  ")
        abas.add(self.aba_monitor, text="  Monitor serial  ")
        abas.add(self.aba_firmware, text="  Firmware  ")
        self.montar_painel(self.aba_painel)
        self.montar_rede(self.aba_rede)
        self.montar_monitor(self.aba_monitor)
        self.montar_firmware(self.aba_firmware)
        self.montar_log()

        self.atualizar_portas()
        self.limpar_painel()
        self.protocol("WM_DELETE_WINDOW", self.sair)
        self.after(50, self.processar_fila)
        self.after(INTERVALO_STATUS_MS, self.consultar_status)

    # ------------------------------------------------------------ layout: comum

    def aplicar_icone(self):
        try:
            if ICONE.is_file():
                self.iconbitmap(default=str(ICONE))
            elif LOGO.is_file():
                self.iconphoto(True, tk.PhotoImage(file=str(LOGO)))
        except tk.TclError:
            pass

    def montar_cabecalho(self):
        f = ttk.Frame(self, padding=(10, 8, 10, 0))
        f.pack(fill="x")
        try:
            img = tk.PhotoImage(file=str(LOGO))
            fator = max(1, img.width() // 110)          # ~110 px de largura
            self.logo = img.subsample(fator, fator)     # guarda referência (senão o Tk descarta)
            ttk.Label(f, image=self.logo).pack(side="left")
        except tk.TclError:
            pass
        textos = ttk.Frame(f)
        textos.pack(side="left", padx=12)
        ttk.Label(textos, text="Inter Loki", font=("Segoe UI", 15, "bold")).pack(anchor="w")
        ttk.Label(textos, text="Controlador de relés via Ethernet ou Wi-Fi (ESP32) - status, rede e firmware pela USB",
                  foreground="gray").pack(anchor="w")

    def montar_conexao(self):
        f = ttk.LabelFrame(self, text="Conexão", padding=8)
        f.pack(fill="x", padx=10, pady=(10, 0))
        ttk.Label(f, text="Porta:").pack(side="left")
        self.cb_porta = ttk.Combobox(f, width=40, state="readonly")
        self.cb_porta.pack(side="left", padx=5)
        ttk.Button(f, text="↻", width=3, command=self.atualizar_portas).pack(side="left")
        self.bt_conectar = ttk.Button(f, text="Conectar", command=self.alternar_conexao)
        self.bt_conectar.pack(side="left", padx=5)
        self.lb_status = ttk.Label(f, text="Desconectado", foreground="gray")
        self.lb_status.pack(side="left", padx=10)

    def montar_log(self):
        f = ttk.LabelFrame(self, text="Log", padding=8)
        f.pack(fill="x", padx=10, pady=(0, 10))
        self.log = tk.Text(f, height=5, state="disabled", font=("Consolas", 9))
        self.log.pack(fill="x")

    def escrever_log(self, texto):
        self.log.config(state="normal")
        self.log.insert("end", f"{datetime.now():%H:%M:%S}  {texto}\n")
        linhas = int(self.log.index("end-1c").split(".")[0])
        if linhas > 500:
            self.log.delete("1.0", f"{linhas - 500}.0")
        self.log.see("end")
        self.log.config(state="disabled")

    # ------------------------------------------------------------ layout: aba Painel

    def montar_painel(self, aba):
        topo = ttk.Frame(aba)
        topo.pack(fill="x")

        modo = ttk.LabelFrame(topo, text="Modo de operação", padding=8)
        modo.pack(side="left", fill="y")
        self.lb_modo = tk.Label(modo, text="—", width=14, font=("Segoe UI", 16, "bold"),
                                foreground="white", background=CINZA, padx=10, pady=8)
        self.lb_modo.pack()
        self.lb_modo_info = ttk.Label(modo, text="", foreground="gray", wraplength=200, justify="center")
        self.lb_modo_info.pack(pady=(6, 0))

        info = ttk.LabelFrame(topo, text="Estado", padding=8)
        info.pack(side="left", fill="both", expand=True, padx=(8, 0))
        campos = (("Chave PULSA:", "lb_pulsa"), ("Rede:", "lb_rede"), ("IP:", "lb_ip"),
                  ("Firmware:", "lb_fw"), ("ID do dispositivo:", "lb_id"), ("Hostname / MAC:", "lb_host"),
                  ("Clientes WebSocket:", "lb_clientes"), ("Ligado há:", "lb_uptime"))
        for r, (titulo, nome) in enumerate(campos):
            ttk.Label(info, text=titulo).grid(row=r, column=0, sticky="w", padx=(0, 10))
            lb = ttk.Label(info, text="—")
            lb.grid(row=r, column=1, sticky="w")
            setattr(self, nome, lb)

        reles = ttk.LabelFrame(aba, text="Relés", padding=8)
        reles.pack(fill="x", pady=(8, 0))
        self.var_ms = tk.StringVar(value="500")
        self.indicadores, self.botoes_rele = [], []
        for i in range(N_RELES):
            n = i + 1
            ttk.Label(reles, text=f"Relé {n}", font=("Segoe UI", 10, "bold")).grid(row=i, column=0, sticky="w",
                                                                                 pady=3)
            ind = tk.Label(reles, text="—", width=8, foreground="white", background=CINZA,
                           font=("Segoe UI", 9, "bold"))
            ind.grid(row=i, column=1, padx=8)
            self.indicadores.append(ind)
            bts = [
                ttk.Button(reles, text="Ligar", command=lambda n=n: self.cmd_rele("set", n, state=True)),
                ttk.Button(reles, text="Desligar", command=lambda n=n: self.cmd_rele("set", n, state=False)),
                ttk.Button(reles, text="Inverter", command=lambda n=n: self.cmd_rele("toggle", n)),
                ttk.Button(reles, text="Pulso", command=lambda n=n: self.cmd_pulso(n)),
            ]
            for c, b in enumerate(bts):
                b.grid(row=i, column=2 + c, padx=2)
            self.botoes_rele += bts

        extra = ttk.Frame(reles)
        extra.grid(row=N_RELES, column=0, columnspan=6, sticky="w", pady=(8, 0))
        ttk.Label(extra, text="Duração do pulso (ms):").pack(side="left")
        ttk.Spinbox(extra, from_=1, to=PULSO_MAX_MS, increment=100, width=8,
                    textvariable=self.var_ms).pack(side="left", padx=5)
        b_on = ttk.Button(extra, text="Ligar todos", command=lambda: self.cmd_todos(True))
        b_off = ttk.Button(extra, text="Desligar todos", command=lambda: self.cmd_todos(False))
        b_on.pack(side="left", padx=(20, 2))
        b_off.pack(side="left", padx=2)
        self.botoes_rele += [b_on, b_off]

        rodape = ttk.Frame(aba)
        rodape.pack(fill="x", pady=(8, 0))
        self.var_auto = tk.BooleanVar(value=True)
        ttk.Checkbutton(rodape, text=f"Atualizar status a cada {INTERVALO_STATUS_MS // 1000} s",
                        variable=self.var_auto).pack(side="left")
        ttk.Button(rodape, text="Atualizar agora", command=lambda: self.mandar({"cmd": "status"}, None)
                   ).pack(side="left", padx=8)
        ttk.Label(aba, text="Comandos de relé só funcionam com a chave em LIGA (modo automático). "
                            "Em DESLIGA o firmware mantém os relés desligados.",
                  foreground="gray").pack(anchor="w", pady=(6, 0))

    # ------------------------------------------------------------ layout: aba Rede

    def montar_rede(self, aba):
        f = ttk.LabelFrame(aba, text="Configuração de rede salva na ESP32 (usada ao ligar a máquina)", padding=8)
        f.pack(fill="x")
        f.columnconfigure(1, weight=1)

        # interface: só uma fica ativa
        self.var_wifi = tk.BooleanVar(value=False)
        ttk.Label(f, text="Interface:").grid(row=0, column=0, sticky="w", pady=2)
        modo_rede = ttk.Frame(f)
        modo_rede.grid(row=0, column=1, sticky="w")
        ttk.Radiobutton(modo_rede, text="Ethernet (cabo)", value=False, variable=self.var_wifi,
                        command=self.alternar_wifi).pack(side="left")
        ttk.Radiobutton(modo_rede, text="Wi-Fi", value=True, variable=self.var_wifi,
                        command=self.alternar_wifi).pack(side="left", padx=12)

        self.fr_wifi = ttk.Frame(f)
        self.fr_wifi.grid(row=1, column=0, columnspan=2, sticky="ew", pady=(2, 4))
        ttk.Label(self.fr_wifi, text="Rede (SSID):", width=16).grid(row=0, column=0, sticky="w", pady=2)
        self.cb_ssid = ttk.Combobox(self.fr_wifi, width=30)
        self.cb_ssid.grid(row=0, column=1, sticky="w", pady=2)
        self.bt_scan = ttk.Button(self.fr_wifi, text="Procurar redes", command=self.procurar_redes)
        self.bt_scan.grid(row=0, column=2, sticky="w", padx=6)
        self.lb_scan = ttk.Label(self.fr_wifi, text="", foreground="gray")
        self.lb_scan.grid(row=0, column=3, sticky="w")
        ttk.Label(self.fr_wifi, text="Senha:", width=16).grid(row=1, column=0, sticky="w", pady=2)
        self.en_wpass = ttk.Entry(self.fr_wifi, width=32, show="•")
        self.en_wpass.grid(row=1, column=1, sticky="w", pady=2)
        self.var_ver_senha = tk.BooleanVar(value=False)
        ttk.Checkbutton(self.fr_wifi, text="mostrar", variable=self.var_ver_senha,
                        command=lambda: self.en_wpass.config(show="" if self.var_ver_senha.get() else "•")
                        ).grid(row=1, column=2, sticky="w", padx=6)
        self.lb_wpass = ttk.Label(self.fr_wifi, text="vazio = rede aberta", foreground="gray")
        self.lb_wpass.grid(row=2, column=1, columnspan=3, sticky="w")
        self.wifi_tem_senha = False
        self.ssid_salvo = ""
        self.redes_wifi = {}

        self.var_ipfixo = tk.BooleanVar(value=False)
        ttk.Label(f, text="Endereço IP:").grid(row=2, column=0, sticky="w", pady=2)
        modo = ttk.Frame(f)
        modo.grid(row=2, column=1, sticky="w")
        ttk.Radiobutton(modo, text="DHCP", value=False, variable=self.var_ipfixo,
                        command=self.alternar_ipfixo).pack(side="left")
        ttk.Radiobutton(modo, text="IP fixo", value=True, variable=self.var_ipfixo,
                        command=self.alternar_ipfixo).pack(side="left", padx=12)

        self.campos_ip = {}
        for r, (chave, titulo) in enumerate((("ip", "IP:"), ("gateway", "Gateway:"),
                                             ("subnet", "Máscara:"), ("dns", "DNS:")), start=3):
            ttk.Label(f, text=titulo).grid(row=r, column=0, sticky="w", pady=2)
            en = ttk.Entry(f, width=20, font=("Consolas", 10))
            en.grid(row=r, column=1, sticky="w", pady=2)
            self.campos_ip[chave] = en
        ttk.Label(f, text="Hostname:").grid(row=7, column=0, sticky="w", pady=2)
        self.en_host = ttk.Entry(f, width=32)
        self.en_host.grid(row=7, column=1, sticky="w", pady=2)
        ttk.Label(f, text="ID do dispositivo:").grid(row=8, column=0, sticky="w", pady=2)
        self.en_id = ttk.Entry(f, width=32)
        self.en_id.grid(row=8, column=1, sticky="w", pady=2)
        ttk.Label(f, text="identifica o módulo (hello/status/pong): letras, números, '-', '_' e '.', até 32",
                  foreground="gray").grid(row=9, column=1, sticky="w")
        ttk.Label(f, text="Novo token:").grid(row=10, column=0, sticky="w", pady=2)
        self.en_token = ttk.Entry(f, width=32, show="•")
        self.en_token.grid(row=10, column=1, sticky="w", pady=2)
        ttk.Label(f, text="vazio = manter o atual (8 a 64 caracteres; usado pelo WebSocket e pela página web)",
                  foreground="gray").grid(row=11, column=1, sticky="w")

        bts = ttk.Frame(f)
        bts.grid(row=12, column=0, columnspan=2, sticky="w", pady=(10, 0))
        self.botoes_rede = [
            ttk.Button(bts, text="Ler da ESP32", command=lambda: self.mandar({"cmd": "config_get"}, "ler rede")),
            ttk.Button(bts, text="Salvar e reiniciar", command=self.salvar_rede),
            ttk.Button(bts, text="Restaurar padrões", command=self.restaurar_rede),
            ttk.Button(bts, text="Reiniciar ESP32", command=self.reiniciar),
        ]
        for b in self.botoes_rede:
            b.pack(side="left", padx=(0, 6))
        self.lb_rede_msg = ttk.Label(f, text="", foreground="gray")
        self.lb_rede_msg.grid(row=13, column=0, columnspan=2, sticky="w", pady=(8, 0))
        self.alternar_ipfixo()
        self.alternar_wifi()

        dica = ttk.LabelFrame(aba, text="Acesso pela rede", padding=8)
        dica.pack(fill="x", pady=(8, 0))
        self.lb_acesso = ttk.Label(dica, text="Conecte para ver o endereço.", justify="left")
        self.lb_acesso.pack(anchor="w")
        ttk.Button(dica, text="Abrir página de manutenção", command=self.abrir_pagina).pack(anchor="w", pady=(6, 0))

    def alternar_wifi(self):
        if self.var_wifi.get():
            self.fr_wifi.grid()
        else:
            self.fr_wifi.grid_remove()

    def procurar_redes(self):
        if self.mandar({"cmd": "wifi_scan"}, "procurar redes Wi-Fi"):
            self.bt_scan.config(state="disabled")
            self.lb_scan.config(text="procurando...", foreground=AMARELO)
            self.after(15000, lambda: self.bt_scan.config(state="normal"))

    def mostrar_redes_wifi(self, redes):
        self.bt_scan.config(state="normal")
        self.redes_wifi = {r.get("ssid", ""): r for r in redes}
        self.cb_ssid["values"] = [r.get("ssid", "") for r in redes]
        self.lb_scan.config(text=f"{len(redes)} rede(s) encontrada(s)" if redes else "nenhuma rede encontrada",
                            foreground=VERDE if redes else "red")
        if redes and not self.cb_ssid.get():
            self.cb_ssid.current(0)
        if redes:
            self.escrever_log("[wifi] " + ", ".join(f"{r.get('ssid')} ({r.get('rssi')} dBm"
                                                    f"{'' if r.get('secure') else ', aberta'})" for r in redes[:8]))

    def alternar_ipfixo(self):
        estado = "normal" if self.var_ipfixo.get() else "disabled"
        for en in self.campos_ip.values():
            en.config(state=estado)

    # ------------------------------------------------------------ layout: aba Monitor

    def montar_monitor(self, aba):
        topo = ttk.Frame(aba)
        topo.pack(fill="x")
        self.var_rolar = tk.BooleanVar(value=True)
        self.var_pausar = tk.BooleanVar(value=False)
        self.var_ocultar_poll = tk.BooleanVar(value=True)
        ttk.Checkbutton(topo, text="Rolagem automática", variable=self.var_rolar).pack(side="left")
        ttk.Checkbutton(topo, text="Pausar", variable=self.var_pausar,
                        command=self.alternar_pausa_monitor).pack(side="left", padx=(8, 0))
        ttk.Checkbutton(topo, text="Ocultar consulta periódica de status", variable=self.var_ocultar_poll
                        ).pack(side="left", padx=(8, 0))
        ttk.Button(topo, text="Salvar...", command=self.salvar_monitor).pack(side="right")
        ttk.Button(topo, text="Limpar", command=self.limpar_monitor).pack(side="right", padx=5)

        caixa = ttk.Frame(aba)
        caixa.pack(fill="both", expand=True, pady=(6, 0))
        self.tx_monitor = tk.Text(caixa, state="disabled", font=("Consolas", 9), wrap="char",
                                  background="#1e1e1e", foreground="#d4d4d4", insertbackground="white")
        sb = ttk.Scrollbar(caixa, orient="vertical", command=self.tx_monitor.yview)
        self.tx_monitor.configure(yscrollcommand=sb.set)
        self.tx_monitor.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        cores = {"hora": "#808080", "tx": "#4fc1ff", "estado": "#6a9955", "erro": "#f44747",
                 "rede": "#dcdcaa", "log": "#c586c0", "sistema": "#808080"}
        for tag, cor in cores.items():
            self.tx_monitor.tag_configure(tag, foreground=cor)
        self.pendentes_monitor = []

        envio = ttk.Frame(aba)
        envio.pack(fill="x", pady=(6, 0))
        ttk.Label(envio, text="Enviar:").pack(side="left")
        self.en_monitor = ttk.Entry(envio, font=("Consolas", 10))
        self.en_monitor.pack(side="left", fill="x", expand=True, padx=5)
        self.en_monitor.bind("<Return>", lambda _e: self.enviar_monitor())
        self.en_monitor.bind("<Up>", lambda _e: self.historico_monitor(-1))
        self.en_monitor.bind("<Down>", lambda _e: self.historico_monitor(1))
        ttk.Button(envio, text="Enviar ▶", command=self.enviar_monitor).pack(side="left")
        ttk.Label(aba, text='Ex.: {"cmd":"status"}   {"cmd":"set","relay":1,"state":true}   '
                            '{"cmd":"pulse","relay":2,"ms":500}   rede   (↑/↓: histórico)',
                  foreground="gray").pack(anchor="w")
        self.hist_monitor, self.pos_hist = [], 0

    # ------------------------------------------------------------ layout: aba Firmware

    def montar_firmware(self, aba):
        f = ttk.LabelFrame(aba, text="Compilar e gravar firmware na ESP32 (PlatformIO, pela USB)", padding=8)
        f.pack(fill="x")
        f.columnconfigure(1, weight=1)
        ttk.Label(f, text="Projeto:").grid(row=0, column=0, sticky="w")
        ttk.Label(f, text=str(PROJETO)).grid(row=0, column=1, sticky="w")
        ttk.Label(f, text="Versão a gravar:").grid(row=1, column=0, sticky="w")
        ttk.Label(f, text=versao_do_firmware() or "(include/config.h não encontrado)").grid(row=1, column=1,
                                                                                             sticky="w")
        ttk.Label(f, text="Na placa:").grid(row=2, column=0, sticky="w")
        self.lb_versao = ttk.Label(f, text="(conecte para ver a versão)", foreground="gray")
        self.lb_versao.grid(row=2, column=1, sticky="w")

        self.bt_gravar = ttk.Button(f, text="Compilar e gravar", command=self.gravar_firmware)
        self.bt_gravar.grid(row=3, column=0, sticky="w", pady=(10, 0))
        self.pb = ttk.Progressbar(f, maximum=100)
        self.pb.grid(row=3, column=1, sticky="ew", padx=(10, 0), pady=(10, 0))
        ttk.Label(f, text="A configuração de rede salva na ESP32 é mantida. A 1ª compilação demora ~1-2 min. "
                          "Pela rede, use a página de manutenção (aba Rede).",
                  foreground="gray", wraplength=640, justify="left").grid(row=4, column=1, sticky="w",
                                                                          padx=(10, 0))

        saida = ttk.LabelFrame(aba, text="Saída da gravação", padding=8)
        saida.pack(fill="both", expand=True, pady=(8, 0))
        self.tx_gravacao = tk.Text(saida, height=10, state="disabled", font=("Consolas", 9))
        self.tx_gravacao.pack(fill="both", expand=True)

    def saida_gravacao(self, texto, limpar=False):
        t = self.tx_gravacao
        t.config(state="normal")
        if limpar:
            t.delete("1.0", "end")
        t.insert("end", texto + "\n")
        t.see("end")
        t.config(state="disabled")

    # ------------------------------------------------------------ conexão

    def atualizar_portas(self):
        portas = list(serial.tools.list_ports.comports())
        self.portas = [p.device for p in portas]
        self.cb_porta["values"] = [f"{p.device} - {p.description}" for p in portas]
        esp = next((i for i, p in enumerate(portas) if p.vid in VIDS_ESP32), None)
        if esp is not None:
            self.cb_porta.current(esp)
        elif portas:
            self.cb_porta.current(0)
        else:
            self.cb_porta.set("")

    def porta_selecionada(self):
        i = self.cb_porta.current()
        if i < 0:
            messagebox.showwarning("Porta", "Selecione a porta da ESP32.")
            return None
        return self.portas[i]

    def alternar_conexao(self):
        if self.leitor:
            self.desconectar()
            return
        porta = self.porta_selecionada()
        if not porta:
            return
        try:
            self.leitor = LeitorSerial(porta, self.fila)
        except serial.SerialException as e:
            messagebox.showerror("Erro ao conectar",
                                 f"{e}\n\nOutro programa (VS Code/PlatformIO, monitor serial) pode estar usando a porta.")
            self.leitor = None
            return
        self.leitor.start()
        self.monitor("sistema", f"--- conectado em {porta} ({BAUD}) ---")
        self.firmware_ok = False
        self.bt_conectar.config(text="Desconectar")
        self.status(f"Conectado em {porta} (aguardando firmware...)", AMARELO)
        self.pingar(self.leitor, 5)

    def pingar(self, leitor, tentativas):
        """Repete o ping até o firmware responder (ele pode estar reiniciando)."""
        if leitor is not self.leitor or self.firmware_ok:
            return
        if not tentativas:
            self.status("Sem resposta do firmware - grave-o na aba Firmware", "red")
            return
        self.mandar({"cmd": "ping"}, None)
        self.after(1000, lambda: self.pingar(leitor, tentativas - 1))

    def desconectar(self):
        if self.leitor:
            self.leitor.fechar()
            self.leitor = None
            self.monitor("sistema", "--- desconectado ---")
        self.firmware_ok = False
        self.bt_conectar.config(text="Conectar")
        self.status("Desconectado", "gray")
        self.limpar_painel()

    def status(self, texto, cor):
        self.lb_status.config(text=texto, foreground=cor)

    def reconectar(self, porta, tentativas=5):
        """Reabre a porta após gravar/reiniciar (a porta USB pode demorar a voltar)."""
        if self.leitor:
            return
        self.atualizar_portas()
        if porta in self.portas:
            self.cb_porta.current(self.portas.index(porta))
            self.alternar_conexao()
        elif tentativas:
            self.after(1000, lambda: self.reconectar(porta, tentativas - 1))

    # ------------------------------------------------------------ envio de comandos

    def mandar(self, cmd, descricao, mostrar=None):
        """Envia um comando JSON. 'descricao' (ou None) aparece no log ao chegar o ack/erro."""
        if not self.leitor:
            if descricao:
                messagebox.showwarning("Serial", "Conecte à ESP32 primeiro.")
            return False
        cmd = dict(cmd)
        cmd["id"] = self.prox_id
        if descricao:
            self.pendentes[self.prox_id] = descricao
        self.prox_id += 1
        try:
            self.leitor.enviar(json.dumps(cmd, separators=(",", ":")), mostrar)
        except (serial.SerialException, OSError) as e:
            self.desconectar()
            messagebox.showerror("Serial", str(e))
            return False
        return True

    def cmd_rele(self, cmd, n, **extra):
        if self.modo == "manual":
            messagebox.showwarning("Modo manual", "A chave está fora de LIGA: o firmware bloqueia os comandos de relé.")
            return
        desc = {"set": f"relé {n} {'ligar' if extra.get('state') else 'desligar'}",
                "toggle": f"relé {n} inverter"}.get(cmd, f"relé {n} {cmd}")
        self.mandar({"cmd": cmd, "relay": n, **extra}, desc)

    def cmd_pulso(self, n):
        try:
            ms = int(self.var_ms.get())
        except ValueError:
            ms = 0
        if not 1 <= ms <= PULSO_MAX_MS:
            messagebox.showwarning("Pulso", f"Duração deve ser de 1 a {PULSO_MAX_MS} ms.")
            return
        if self.modo == "manual":
            messagebox.showwarning("Modo manual", "A chave está fora de LIGA: o firmware bloqueia os comandos de relé.")
            return
        self.mandar({"cmd": "pulse", "relay": n, "ms": ms}, f"relé {n} pulso {ms} ms")

    def cmd_todos(self, ligar):
        if self.modo == "manual":
            messagebox.showwarning("Modo manual", "A chave está fora de LIGA: o firmware bloqueia os comandos de relé.")
            return
        self.mandar({"cmd": "all", "state": ligar}, "todos " + ("ligar" if ligar else "desligar"))

    def consultar_status(self):
        if self.leitor and self.firmware_ok and self.var_auto.get() and not self.ocupado:
            self.mandar({"cmd": "status"}, None)
        self.after(INTERVALO_STATUS_MS, self.consultar_status)

    # ------------------------------------------------------------ painel

    def limpar_painel(self):
        self.modo = None
        self.lb_modo.config(text="—", background=CINZA)
        self.lb_modo_info.config(text="desconectado")
        for nome in ("lb_pulsa", "lb_rede", "lb_ip", "lb_fw", "lb_id", "lb_host", "lb_clientes", "lb_uptime"):
            getattr(self, nome).config(text="—", foreground="")
        for ind in self.indicadores:
            ind.config(text="—", background=CINZA)

    def mostrar_modo(self, modo, pulsa=None):
        self.modo = modo
        if modo == "auto":
            self.lb_modo.config(text="AUTOMÁTICO", background=VERMELHO)
            self.lb_modo_info.config(text="chave em LIGA: relés comandados pela rede")
        else:
            self.lb_modo.config(text="MANUAL", background="#555555")
            self.lb_modo_info.config(text="chave fora de LIGA: comandos bloqueados, relés desligados")
        estado = "normal" if modo == "auto" else "disabled"
        for b in self.botoes_rele:
            b.config(state=estado)
        if pulsa is not None:
            self.lb_pulsa.config(text="acionada" if pulsa else "solta",
                                 foreground=AMARELO if pulsa else "")

    def mostrar_reles(self, lista):
        for i, ligado in enumerate(lista[:N_RELES]):
            self.reles[i] = bool(ligado)
            self.indicadores[i].config(text="LIGADO" if ligado else "desligado",
                                       background=VERDE if ligado else CINZA)
        # Placa com menos relés (ex.: WT32-ETH01 tem só o R1)
        for i in range(len(lista), N_RELES):
            self.reles[i] = False
            self.indicadores[i].config(text="não existe", background=CINZA)

    def mostrar_rede(self, m):
        """m: mensagem "net" ou "status" (net_mode, link, ip, subnet, gateway, dns,
        link_mbps, eth_ok, ssid, rssi)."""
        link, ip, mbps = m.get("link"), m.get("ip"), m.get("link_mbps")
        if m.get("net_mode") == "wifi":
            ssid = m.get("ssid") or "?"
            if not link:
                self.lb_rede.config(text=f'Wi-Fi "{ssid}": desconectado', foreground="red")
            elif not ip or ip == "0.0.0.0":
                self.lb_rede.config(text=f'Wi-Fi "{ssid}": aguardando IP', foreground=AMARELO)
            else:
                self.lb_rede.config(text=f'Wi-Fi "{ssid}" - {m.get("rssi", "?")} dBm', foreground=VERDE)
        elif m.get("eth_ok") is False:
            self.lb_rede.config(text="Ethernet parada: LAN8720 não iniciou (veja o monitor serial)",
                                foreground="red")
        elif not link:
            self.lb_rede.config(text="Ethernet: sem link (cabo desconectado?)", foreground="red")
        elif not ip or ip == "0.0.0.0":
            self.lb_rede.config(text=f"Ethernet {mbps or '?'} Mbps, aguardando IP", foreground=AMARELO)
        else:
            self.lb_rede.config(text=f"Ethernet - {mbps or '?'} Mbps", foreground=VERDE)
        if ip and ip != "0.0.0.0":
            tipo = "fixo" if m.get("static_ip") else "DHCP"
            extra = "  ".join(f"{t} {m[k]}" for k, t in (("subnet", "máscara"), ("gateway", "gateway"),
                                                          ("dns", "DNS")) if m.get(k))
            self.lb_ip.config(text=f"{ip} ({tipo})" + (f"   {extra}" if extra else ""))
        else:
            self.lb_ip.config(text="—")
        self.ip_atual = ip if link and ip and ip != "0.0.0.0" else None
        if self.ip_atual:
            self.lb_acesso.config(text=f"Página de manutenção:  http://{self.ip_atual}/\n"
                                       f"WebSocket de comandos:  ws://{self.ip_atual}:81/?token=<token>")
        else:
            self.lb_acesso.config(text="A ESP32 ainda não tem IP na rede.")

    def mostrar_status(self, s):
        self.mostrar_modo(s.get("mode"), s.get("switch_pulse"))
        self.mostrar_reles(s.get("relays", []))
        self.mostrar_rede(s)
        self.lb_fw.config(text=f"v{s.get('version', '?')}")
        self.lb_id.config(text=s.get("device_id", "—"))
        self.lb_host.config(text=f"{s.get('device', '?')}  /  {s.get('mac', '?')}")
        self.lb_clientes.config(text=str(s.get("clients", "—")))
        seg = int(s.get("uptime_s", 0))
        self.lb_uptime.config(text=f"{seg // 86400}d {seg % 86400 // 3600:02d}:{seg % 3600 // 60:02d}:{seg % 60:02d}")

    # ------------------------------------------------------------ rede

    def mostrar_config(self, c):
        self.var_wifi.set(c.get("net_mode") == "wifi")
        self.alternar_wifi()
        self.ssid_salvo = c.get("wifi_ssid", "")
        self.cb_ssid.set(self.ssid_salvo)
        self.wifi_tem_senha = bool(c.get("wifi_has_password"))
        self.lb_wpass.config(text="vazio = manter a senha salva" if self.wifi_tem_senha else "vazio = rede aberta")
        self.en_wpass.delete(0, "end")
        self.en_id.delete(0, "end")
        self.en_id.insert(0, c.get("device_id", ""))
        self.var_ipfixo.set(bool(c.get("static_ip")))
        self.alternar_ipfixo()
        for chave, en in self.campos_ip.items():
            estado = str(en.cget("state"))
            en.config(state="normal")
            en.delete(0, "end")
            en.insert(0, c.get(chave, ""))
            en.config(state=estado)
        self.en_host.delete(0, "end")
        self.en_host.insert(0, c.get("hostname", ""))
        self.lb_rede_msg.config(text=f"Lido da ESP32 às {datetime.now():%H:%M:%S}", foreground="gray")

    def salvar_rede(self):
        wifi = self.var_wifi.get()
        cfg = {"cmd": "config_set", "net_mode": "wifi" if wifi else "eth",
               "static_ip": self.var_ipfixo.get(), "hostname": self.en_host.get().strip(),
               "device_id": self.en_id.get().strip()}
        ssid = self.cb_ssid.get().strip()
        senha = self.en_wpass.get()
        if wifi:
            if not ssid or len(ssid.encode()) > 32:
                messagebox.showwarning("Rede", "Informe a rede Wi-Fi (SSID, até 32 caracteres).")
                return
            if senha and not 8 <= len(senha) <= 64:
                messagebox.showwarning("Rede", "A senha do Wi-Fi deve ter de 8 a 64 caracteres.")
                return
            rede = self.redes_wifi.get(ssid)
            mantem = self.wifi_tem_senha and ssid == self.ssid_salvo
            if not senha and not mantem and rede and rede.get("secure"):
                messagebox.showwarning("Rede", f'A rede "{ssid}" é protegida: informe a senha.')
                return
            cfg["wifi_ssid"] = ssid
            if senha:
                cfg["wifi_password"] = senha
        if not re.fullmatch(r"[A-Za-z0-9_.-]{1,32}", cfg["device_id"]):
            messagebox.showwarning("Rede", "ID do dispositivo: letras, números, '-', '_' e '.', até 32 caracteres.")
            return
        if cfg["static_ip"]:
            for chave, en in self.campos_ip.items():
                valor = en.get().strip()
                if not ip_valido(valor):
                    messagebox.showwarning("Rede", f"{chave}: endereço IP inválido ({valor or 'vazio'}).")
                    return
                cfg[chave] = valor
        if not re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,30}[A-Za-z0-9])?", cfg["hostname"]):
            messagebox.showwarning("Rede", "Hostname: letras, números e '-', até 32 caracteres.")
            return
        token = self.en_token.get()
        if token:
            if not 8 <= len(token) <= 64:
                messagebox.showwarning("Rede", "O token deve ter de 8 a 64 caracteres.")
                return
            cfg["token"] = token
        resumo = (f'Wi-Fi "{ssid}"' if wifi else "Ethernet") + ", " \
                 + (f"IP fixo {cfg['ip']}" if cfg["static_ip"] else "DHCP") \
                 + f"\nhostname {cfg['hostname']}, ID {cfg['device_id']}" + (", token novo" if token else "")
        if not messagebox.askyesno("Salvar rede", f"Gravar na ESP32 e reiniciar?\n\n{resumo}"):
            return
        mostrar = None
        segredos = {k: "********" for k in ("token", "wifi_password") if k in cfg}
        if segredos:
            mostrar = json.dumps(dict(cfg, **segredos), separators=(",", ":"))
        if self.mandar(cfg, "salvar rede", mostrar=mostrar):
            self.en_token.delete(0, "end")
            self.en_wpass.delete(0, "end")
            self.lb_rede_msg.config(text="Enviado... a ESP32 reinicia ao gravar.", foreground=AMARELO)

    def restaurar_rede(self):
        if messagebox.askyesno("Restaurar padrões", "Apagar a configuração de rede salva e voltar aos padrões "
                                                    "do firmware (Ethernet, DHCP, token padrão; a rede Wi-Fi salva é esquecida)? "
                                                    "A ESP32 reinicia."):
            self.mandar({"cmd": "config_reset"}, "restaurar rede")

    def reiniciar(self):
        if messagebox.askyesno("Reiniciar", "Reiniciar a ESP32? Os relés serão desligados."):
            self.mandar({"cmd": "restart"}, "reiniciar")

    def abrir_pagina(self):
        ip = self.ip_atual
        if not ip:
            messagebox.showinfo("Página de manutenção", "A ESP32 ainda não tem IP na rede.")
            return
        webbrowser.open(f"http://{ip}/")

    # ------------------------------------------------------------ firmware

    def gravar_firmware(self):
        pio = achar_pio()
        if not pio:
            messagebox.showerror("PlatformIO", "Não encontrei o PlatformIO.\n\n"
                                 "Instale a extensão PlatformIO do VS Code ou rode: pip install platformio")
            return
        if not (PROJETO / "platformio.ini").is_file():
            messagebox.showerror("Firmware", f"Não encontrei {PROJETO / 'platformio.ini'}")
            return
        porta = self.porta_selecionada()
        if not porta or not messagebox.askyesno(
                "Gravar firmware", f"Compilar e gravar o firmware v{versao_do_firmware()} na ESP32 em {porta}?\n\n"
                                   "Os relés desligam durante a gravação. A configuração de rede é mantida."):
            return
        self.desconectar()
        self.ocupado = True
        for b in (self.bt_conectar, self.bt_gravar):
            b.config(state="disabled")
        self.pb.config(mode="indeterminate")
        self.pb.start(15)
        self.status("Compilando firmware...", AMARELO)
        self.saida_gravacao(f"> pio run -t upload --upload-port {porta}", limpar=True)
        self.escrever_log(f"[firmware] compilando e gravando em {porta}...")
        cmd = [pio, "run", "-d", str(PROJETO), "-t", "upload", "--upload-port", porta]
        threading.Thread(target=self._gravar_thread, args=(cmd, porta), daemon=True).start()

    def _gravar_thread(self, cmd, porta):
        ultimas = []
        try:
            env = dict(os.environ, PYTHONIOENCODING="utf-8", PLATFORMIO_NO_ANSI="true")
            proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, env=env,
                                    encoding="utf-8", errors="replace", bufsize=1,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            for bruto in proc.stdout:
                for linha in re.sub(r"\x1b\[[0-9;]*m", "", bruto).replace("\r", "\n").splitlines():
                    linha = linha.strip()
                    if not linha:
                        continue
                    ultimas = (ultimas + [linha])[-15:]
                    m = re.search(r"Writing at .*?\((\d+)\s?%\)", linha)
                    if m:
                        self.fila.put({"type": "_progresso", "valor": float(m.group(1))})
                    elif re.search(r"RAM:|Flash:|Connecting|Chip is|Wrote|Hash of data|error|SUCCESS|FAILED|"
                                   r"Compiling|Linking|Uploading", linha, re.I):
                        self.fila.put({"type": "_gravacao", "msg": linha})
            ok = proc.wait() == 0
        except OSError as e:
            ok, ultimas = False, [str(e)]
        self.fila.put({"type": "_gravacao", "fim": True, "ok": ok, "porta": porta,
                       "msg": "firmware gravado com sucesso" if ok else "falha:\n" + "\n".join(ultimas)})

    def fim_gravacao(self, msg):
        self.ocupado = False
        self.pb.stop()
        self.pb.config(mode="determinate")
        self.pb["value"] = 100 if msg["ok"] else 0
        for b in (self.bt_conectar, self.bt_gravar):
            b.config(state="normal")
        if not msg["ok"]:
            self.status("Falha ao gravar - veja a aba Firmware", "red")
            messagebox.showerror("Gravar firmware", msg["msg"][-1500:])
            return
        self.status("Firmware gravado, reconectando...", AMARELO)
        self.after(2000, lambda: self.reconectar(msg["porta"]))

    # ------------------------------------------------------------ monitor serial

    def monitor(self, direcao, texto, tipo_msg=None):
        """direcao: 'rx' (ESP32 -> PC), 'tx' (PC -> ESP32) ou 'sistema'."""
        if self.var_ocultar_poll.get() and tipo_msg in ("_poll", "status"):
            return
        tag = direcao if direcao != "rx" else ""
        if direcao == "rx":
            if tipo_msg == "error":
                tag = "erro"
            elif tipo_msg in ("state", "ack"):
                tag = "estado"
            elif tipo_msg in ("net", "config"):
                tag = "rede"
            elif texto.startswith("["):
                tag = "log"
        seta = {"rx": "←", "tx": "→"}.get(direcao, "•")
        item = (f"{datetime.now():%H:%M:%S.%f}"[:12] + f" {seta} ", texto + "\n", tag)
        if self.var_pausar.get():
            self.pendentes_monitor.append(item)
            del self.pendentes_monitor[:-self.MAX_LINHAS_MONITOR]
            return
        self._inserir_monitor([item])

    def _inserir_monitor(self, itens):
        t = self.tx_monitor
        t.config(state="normal")
        for hora, texto, tag in itens:
            t.insert("end", hora, "hora")
            t.insert("end", texto, tag)
        excesso = int(t.index("end-1c").split(".")[0]) - self.MAX_LINHAS_MONITOR
        if excesso > 0:
            t.delete("1.0", f"{excesso + 1}.0")
        t.config(state="disabled")
        if self.var_rolar.get():
            t.see("end")

    def alternar_pausa_monitor(self):
        if not self.var_pausar.get() and self.pendentes_monitor:
            self._inserir_monitor(self.pendentes_monitor)
            self.pendentes_monitor = []

    def limpar_monitor(self):
        self.tx_monitor.config(state="normal")
        self.tx_monitor.delete("1.0", "end")
        self.tx_monitor.config(state="disabled")
        self.pendentes_monitor = []

    def salvar_monitor(self):
        caminho = filedialog.asksaveasfilename(
            parent=self, title="Salvar monitor serial", initialdir=str(PASTA),
            initialfile=f"monitor_serial_{datetime.now():%Y-%m-%d_%H%M}", defaultextension=".txt",
            filetypes=[("Texto", "*.txt")])
        if caminho:
            Path(caminho).write_text(self.tx_monitor.get("1.0", "end-1c"), encoding="utf-8")
            self.escrever_log(f"[monitor] salvo em {caminho}")

    def enviar_monitor(self):
        texto = self.en_monitor.get().strip()
        if not texto:
            return
        if not self.leitor:
            messagebox.showwarning("Monitor", "Conecte à ESP32 primeiro.")
            return
        mostrar = re.sub(r'("(?:token|wifi_password)"\s*:\s*")[^"]*"', r'\1********"', texto)
        try:
            self.leitor.enviar(texto, mostrar)
        except (serial.SerialException, OSError) as e:
            self.desconectar()
            messagebox.showerror("Serial", str(e))
            return
        if not self.hist_monitor or self.hist_monitor[-1] != texto:
            self.hist_monitor.append(texto)
        self.pos_hist = len(self.hist_monitor)
        self.en_monitor.delete(0, "end")

    def historico_monitor(self, passo):
        if not self.hist_monitor:
            return "break"
        self.pos_hist = max(0, min(len(self.hist_monitor), self.pos_hist + passo))
        self.en_monitor.delete(0, "end")
        if self.pos_hist < len(self.hist_monitor):
            self.en_monitor.insert(0, self.hist_monitor[self.pos_hist])
        return "break"

    # ------------------------------------------------------------ fila de mensagens

    def processar_fila(self):
        while not self.fila.empty():
            msg = self.fila.get()
            tipo = msg.get("type")
            if tipo == "_serial":
                self.monitor(msg["dir"], msg["texto"], msg.get("tipo_msg"))
            elif tipo == "_falha":
                if self.leitor:
                    self.desconectar()
                    messagebox.showerror("Serial", msg.get("msg", "Erro na serial"))
            elif tipo == "_progresso":
                if str(self.pb["mode"]) == "indeterminate":
                    self.pb.stop()
                    self.pb.config(mode="determinate")
                    self.status("Gravando firmware...", AMARELO)
                self.pb["value"] = msg["valor"]
            elif tipo == "_gravacao":
                self.saida_gravacao(msg["msg"])
                if msg.get("fim"):
                    self.escrever_log(f"[firmware] {msg['msg'].splitlines()[0]}")
                    self.fim_gravacao(msg)
            elif tipo == "pong":
                novo = not self.firmware_ok
                self.firmware_ok = True
                versao = msg.get("version", "?")
                self.status(f"Firmware v{versao} OK - {msg.get('device_id') or msg.get('device', '')}", "green")
                self.lb_versao.config(text=f"firmware v{versao}", foreground="green")
                if "mode" in msg:
                    self.mostrar_modo(msg["mode"])
                if novo:
                    self.mandar({"cmd": "status"}, None)
                    self.mandar({"cmd": "config_get"}, None)
            elif tipo == "status":
                self.mostrar_status(msg)
            elif tipo == "state":
                anterior = self.modo
                self.mostrar_modo(msg.get("mode"), msg.get("switch_pulse"))
                self.mostrar_reles(msg.get("relays", []))
                if anterior and anterior != self.modo:
                    self.escrever_log("[chave] modo " + ("AUTOMÁTICO" if self.modo == "auto" else "MANUAL"))
            elif tipo == "wifi_scan":
                self.pendentes.pop(msg.get("id"), None)
                self.mostrar_redes_wifi(msg.get("networks", []))
            elif tipo == "net":
                self.mostrar_rede(msg)
                self.escrever_log("[rede] " + (f"IP {msg.get('ip')} máscara {msg.get('subnet')} "
                                               f"gateway {msg.get('gateway')} DNS {msg.get('dns')}"
                                               if msg.get("ip") else
                                               "link ok" if msg.get("link") else "link perdido"))
            elif tipo == "config":
                self.mostrar_config(msg)
            elif tipo == "ack":
                desc = self.pendentes.pop(msg.get("id"), None)
                if desc:
                    self.escrever_log(f"✓ {desc}")
                    if desc in ("salvar rede", "restaurar rede", "reiniciar"):
                        self.lb_rede_msg.config(text="ESP32 reiniciando...", foreground=AMARELO)
                        self.firmware_ok = False
                        self.after(2500, lambda l=self.leitor: self.pingar(l, 8))
            elif tipo == "error":
                desc = self.pendentes.pop(msg.get("id"), None)
                erro = msg.get("error", "?")
                self.escrever_log(f"✗ {desc + ': ' if desc else ''}{erro}")
                if desc == "salvar rede":
                    self.lb_rede_msg.config(text=f"Erro: {erro}", foreground="red")
                elif desc == "procurar redes Wi-Fi":
                    self.bt_scan.config(state="normal")
                    self.lb_scan.config(text=erro, foreground="red")
        self.after(50, self.processar_fila)

    def sair(self):
        if self.ocupado and not messagebox.askyesno(
                "Sair", "Há uma gravação em andamento. Sair agora pode deixar a ESP32 sem firmware. Sair mesmo assim?"):
            return
        self.desconectar()
        self.destroy()


if __name__ == "__main__":
    App().mainloop()
