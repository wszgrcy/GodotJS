import gd from "godot";
import Papa from "papaparse";

export default class TestPapaparse extends gd.Node {
    _ready() {
        const file = gd.FileAccess.open("res://config/test.notcsv", gd.FileAccess.ModeFlags.READ);
        console.assert(file !== null);
        if (file) {
            let fileContent: string = "";
            while (!file.eof_reached()) {
                fileContent += `${file.get_line()}\n`;
            }
            console.log("Read file:\n", fileContent);
            console.assert(fileContent.includes("TEST,test"));

            const csvFile = Papa.parse(fileContent);
            console.assert(csvFile.data.length > 1);
        }
    }
}
