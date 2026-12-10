<p align="center">
  <img src="../src/apps/res/icons/mkf-light/apps/64/io.github.denysformiga.mkf.svg" width="96" alt="MKF">
</p>

# MKF: Mouse, Keyboard & Files

**MKF** junta dois apps em um só. Ele faz o que o [Deskflow](https://github.com/deskflow/deskflow)
faz (um único mouse e teclado controlando vários computadores, como um KVM sem
vídeo) e também o que um app de envio de arquivos pela rede local como o
[LocalSend](https://localsend.org) faz, só que sem janela nem botão de enviar:
você copia arquivos em um computador e cola no outro.

- Leve o mouse para a tela do outro computador e continue usando o mesmo
  teclado e mouse.
- Copie texto em um computador e cole no outro.
- **Copie arquivos e pastas** no Explorer (Windows) ou no Finder (Mac) e cole com
  Ctrl+V / Cmd+V no outro computador. Funciona nos dois sentidos, com arquivos
  de qualquer tamanho.

Tudo passa direto pela rede local, criptografado, sem nuvem e sem servidor de
terceiros.

## Como funciona o copiar e colar de arquivos

1. Selecione arquivos ou pastas e copie (Ctrl+C no Explorer, Cmd+C no Finder).
2. Leve o mouse para o outro computador e abra a pasta de destino no Explorer
   ou no Finder.
3. Cole (Ctrl+V ou Cmd+V). Uma janelinha no canto da tela mostra o progresso, a
   velocidade e o tempo restante, com um botão para cancelar.

Detalhes:

- Vale sempre a cópia mais recente: se você copiar alguma coisa no próprio
  computador depois, o Ctrl+V / Cmd+V volta a colar normalmente.
- Se a conexão cair no meio, a transferência continua de onde parou.
- Colar texto em caixas de texto (renomear um arquivo, a busca do Explorer ou
  do Finder) continua funcionando normalmente.
- Os arquivos vão por uma conexão própria (porta do MKF + 2, por padrão
  24802), então arquivos grandes não travam o mouse.
- A conexão usa TLS com os mesmos certificados e a mesma lista de
  computadores confiáveis que o MKF já usa para o mouse e o teclado.

## Instalação

Baixe os instaladores na página de [Releases](https://github.com/denysformiga/MKF/releases).

**Windows:** instale o `.msi`. O MKF roda como serviço para funcionar também
na tela de login e nas janelas de administrador (UAC).

**Mac (Apple Silicon):** abra o `.dmg` e arraste o MKF para Aplicativos. Como o
app não tem assinatura da Apple:

1. Na primeira vez que abrir, o macOS vai bloquear. Vá em **Ajustes do Sistema
   → Privacidade e Segurança** e clique em **Abrir Mesmo Assim**.
2. Em **Privacidade e Segurança → Acessibilidade**, ative o MKF. Ele precisa
   disso para controlar o mouse e o teclado e para perceber o Cmd+V no Finder.

A cada nova versão instalada no Mac, remova e adicione o MKF de novo em
Acessibilidade: o macOS trata cada versão sem assinatura como um app novo.

## Configuração

1. No computador que tem o teclado e o mouse, escolha **Servidor**. Nos
   outros, escolha **Cliente** e informe o nome ou o IP do servidor.
2. Na primeira conexão, confirme a impressão digital (fingerprint) do
   certificado quando o MKF pedir.
3. Em **Configure Server**, arraste os computadores para a posição em que estão
   na mesa.

### Telas de tamanhos diferentes

A grade do **Configure Server** só liga bordas inteiras. Para alinhar telas de
tamanhos diferentes (por exemplo, um notebook de 13" ao lado de um monitor de
43"), use um arquivo de configuração próprio, marcando em
**Settings → Use external config file**. Cada borda aceita um trecho, em
porcentagem, contado de cima para baixo:

```
section: screens
	PC:
	MacBook:
end

section: links
	PC:
		left(65,100) = MacBook
	MacBook:
		right = PC(65,100)
end
```

Nesse exemplo só os 35% de baixo da borda esquerda do monitor levam ao
MacBook, como se as duas telas estivessem alinhadas pela parte de baixo.

## Compatibilidade

- Copiar e colar arquivos: Windows 10/11 e macOS (Apple Silicon), nos dois
  sentidos, usando o Explorer e o Finder.
- Mouse, teclado e texto: tudo o que o Deskflow 1.27 suporta, incluindo
  Linux. No Linux ainda não há copiar e colar de arquivos.
- A atualização automática está desligada, porque ela oferecia a versão oficial
  do Deskflow.

## Para desenvolvedores

- O copiar e colar de arquivos fica em [`src/lib/fileshare`](../src/lib/fileshare):
  - `FileShareService`: avisa o outro computador quando há arquivos copiados e
    faz o download quando você cola.
  - `Conn`: conexões TCP com TLS.
  - `Transfer`: lista de arquivos e envio por streaming, com retomada.
  - `PlatformWin` e `PlatformMac`: área de transferência e atalho de colar em
    cada sistema.
- O MKF no Windows roda elevado (como SYSTEM). Nesse modo ele não enxerga os
  arquivos que o Explorer coloca na área de transferência, então lê a lista
  com um processo auxiliar (`mkf-core --fileshare-clipboard-files`) que roda
  como o usuário logado.
- O GitHub Actions ([`build-installers.yml`](workflows/build-installers.yml))
  gera o `.msi` do Windows e o `.dmg` do Mac a cada envio. Uma tag `v*`
  publica os dois numa release.
- Para compilar localmente, siga as instruções de build do
  [Deskflow](https://github.com/deskflow/deskflow/wiki/Building): o processo é
  o mesmo.
- O ícone e as imagens do instalador são gerados por
  [`deploy/brand/make_brand.py`](../deploy/brand/make_brand.py).

## Créditos e licença

O MKF é um fork do [Deskflow](https://github.com/deskflow/deskflow), que por
sua vez descende do Synergy. Todo o compartilhamento de mouse, teclado e texto é
trabalho dos desenvolvedores do Deskflow e do Synergy. O MKF não é feito nem
endossado por eles.

O MKF é distribuído sob a mesma licença do Deskflow, a
[GPL 2.0 com a exceção do OpenSSL](../LICENSE). O código-fonte completo está
neste repositório.
