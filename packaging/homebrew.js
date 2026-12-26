// Entry for the websrv launcher (https://github.com/ps5-payload-dev/websrv).
// "daemon" starts the program in the background, so it keeps running after the
// launcher is closed. It then opens its own page in the console's browser.
async function main() {
    const name = "eboot.elf";
    return {
        mainText: "ProsperoTorrent",
        secondaryText: "Torrent manager",
        onclick: async () => ({ path: window.workingDir + "/" + name, args: [name], daemon: true })
    };
}
