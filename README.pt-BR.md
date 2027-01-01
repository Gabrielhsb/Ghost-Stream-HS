# Ghost Stream-HS

Uma edição do [Ghost Stream](https://github.com/theghostonline1/Ghost-Stream), criado
por **theghostonline** e modificado por **HS** em dezembro de 2026. Versão `1.0.2-HS1`:
Ghost Stream 1.0.2, primeira versão HS. O que mudou:

- Roda no firmware 14.42
- Em português ou inglês: segue o idioma do console, ou escolha em Ajustes > Idioma
- A versão aparece no app, e `ghoststream-hs.elf` aparece na lista de processos

Ele usa o mesmo ID do original, então substitui o app original. O visualizador do
computador é o mesmo do original. Daqui para baixo, o texto é do projeto original,
inclusive os links de doação, que apoiam o autor dele.

[![Buy Me a Coffee](https://img.shields.io/badge/Buy_Me_a_Coffee-Support_this_project-8466FF?style=for-the-badge&logo=buymeacoffee&logoColor=white)](https://buymeacoffee.com/theghostonline) [![Ko-fi](https://img.shields.io/badge/Ko--fi-8466FF?style=for-the-badge&logo=kofi&logoColor=white)](https://ko-fi.com/theghostonline) [![Discord](https://img.shields.io/badge/Discord-%23ghost--stream-8466FF?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/WnNhzrUYE2)

[English](README.md) | Português

Transmita o PS5 para um PC, um Mac ou o OBS pela sua rede. Ele usa a captura e o
codificador de vídeo do próprio console, então o jogo roda como sempre.

## O que funciona

- Tudo o que está na tela, jogos e menu inicial, codificado no hardware do PS5:
  H.264 até 4K60, HEVC em 1080p, 1440p e 4K60, até 150 Mbps
- Áudio do jogo em AAC
- Visualizadores para Windows, macOS e Linux que decodificam na placa de vídeo
- OBS: adicione o console como Fonte de mídia, com ou sem um visualizador aberto
- Em rede cabeada, são cerca de 25 a 45 ms do console até a tela do Mac em 4K60 HEVC
- Uma imagem de teste, para conferir a rede sem abrir um jogo
- Funciona com o PS VR2 em uso: transmite o que aparece na TV e acompanha quando
  o headset liga ou desliga

## Requisitos

Um PS5 com jailbreak e o Payload Manager. O original foi testado no 13.60, e
esta edição no 14.42.

O app aparece em português quando o idioma do PS5 é português.
Para trocar, vá em Ajustes > Idioma.

## Instalação

1. Baixe `Ghost-Stream-HS-1.0.2-HS1.zip` e `ps5stream-engine.elf` da
   [versão mais recente](../../releases/latest).
2. Envie o `ps5stream-engine.elf` pela página do Payload Manager. Não precisa
   executar: o app encontra o arquivo em `local/ps5stream-engine/` e inicia sozinho.
3. Descompacte o app e copie a pasta `PPSA99460` para `/data/homebrew/` no console.
   O ShadowMount+ instala como um bloco "Ghost Stream-HS" no menu.
4. Baixe o visualizador do seu computador na
   [página do projeto original](https://github.com/theghostonline1/Ghost-Stream/releases/latest).

## Como usar

Abra primeiro o visualizador e depois o Ghost Stream no PS5. O visualizador encontra
o console sozinho. Escolha os ajustes e aperte **Transmitir**.

**Windows.** Descompacte `Ghost-Stream-Viewer-Windows.zip` e execute
`GhostStreamViewer.exe`. Quando o Windows perguntar, libere no firewall para redes
privadas.

**macOS** (12 ou mais recente, Apple silicon ou Intel). Descompacte
`Ghost-Stream-Viewer-macOS.zip` e rode:

    cd Ghost-Stream-Viewer
    xattr -dr com.apple.quarantine .
    ./ps5stream-view

**Linux** (x86_64, glibc 2.35 ou mais recente, ou seja, Ubuntu 22.04 em diante).
Descompacte `Ghost-Stream-Viewer-Linux.zip` e rode `./ghost-stream-viewer`. Ele usa
VAAPI quando a placa de vídeo tem suporte.

Se o visualizador não encontrar o console, informe o IP dele:
`ps5stream-view 192.168.1.20`. O PS5 envia para a porta UDP 9960 e escuta na 9961.

**OBS.** Em Fontes, clique em + e escolha Fonte de mídia. Desmarque Arquivo local,
coloque `http://<ip-do-ps5>:9963/stream.ts` em Entrada e `mpegts` em Formato de
entrada. O Buffer de rede em 0 ou 1 MB mantém o atraso baixo. O endereço aparece na
página Transmitir.

## Ajustes

- **Codec.** O HEVC fica melhor com o mesmo bitrate. Use H.264 se o computador não
  decodifica HEVC.
- **Resolução e quadros/s.** De 720p a 4K, a 30 ou 60 fps.
- **Bitrate.** No cabo, 4K60 HEVC fica limpo entre 40 e 60 Mbps. No Wi-Fi, comece
  perto de 20 e suba enquanto a página Dados não mostrar pacotes perdidos.
- **Fonte.** "A tela" transmite o console. "Teste" transmite uma imagem animada,
  codificada por software, para testar a rede.

## Compilação, créditos e licença

Estão no [README em inglês](README.md#building). A licença é GPL-3.0-or-later, veja
[LICENSE](LICENSE).
