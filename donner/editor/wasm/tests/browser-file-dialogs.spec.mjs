import assert from "node:assert/strict";
import fs from "node:fs";
import { test } from "node:test";
import vm from "node:vm";

const script = fs.readFileSync(new URL("../browser-file-dialogs.js", import.meta.url), "utf8");
function fixture(overrides = {}) {
  const host = { TextEncoder, Blob, ...overrides };
  vm.runInNewContext(script, host);
  return host.__donnerFileDialogs;
}

test("native open reads only the file chosen by the user", async () => {
  let calls = 0;
  const api = fixture({
    showOpenFilePicker: async () => {
      ++calls;
      return [{ getFile: async () => ({ name: "art.svg", size: 6, text: async () => "<svg/>" }) }];
    },
  });
  const result = await api.run(1, 0, "", "", false);
  assert.equal(calls, 1);
  assert.equal(result.source, "<svg/>");
  assert.equal(result.name, "art.svg");
});

test("cancelled pickers preserve the previous file handle", async () => {
  const handle = {
    getFile: async () => ({ name: "old.svg", size: 6, text: async () => "<svg/>" }),
  };
  const api = fixture({ showOpenFilePicker: async () => [handle] });
  await api.run(1, 0, "", "", false);
  api.acceptOpen(1, true);
  api.host.showOpenFilePicker = async () => {
    throw { name: "AbortError" };
  };
  assert.equal((await api.run(1, 0, "", "", false)).status, 1);
  assert.equal(api.sessions.get(1).handle, handle);
});

test("oversized files are rejected before their contents are read", async () => {
  let read = false;
  const api = fixture({
    showOpenFilePicker: async () => [{
      getFile: async () => ({
        size: 8 * 1024 * 1024 + 1,
        text: async () => {
          read = true;
          return "";
        },
      }),
    }],
  });
  assert.equal((await api.run(1, 0, "", "", false)).status, 2);
  assert.equal(read, false);
});

test("save chooses a destination before receiving the final source", async () => {
  const events = [];
  const handle = {
    name: "new.svg",
    createWritable: async () => ({
      write: async (source) => events.push(source),
      close: async () => events.push("closed"),
    }),
  };
  const api = fixture({
    showSaveFilePicker: async () => {
      events.push("picker");
      return handle;
    },
  });
  assert.equal((await api.run(1, 1, "new.svg", "", true)).status, 0);
  assert.deepEqual(events, ["picker"]);
  assert.equal((await api.run(1, 2, "", "<svg id='latest'/>", false)).status, 0);
  assert.deepEqual(events, ["picker", "<svg id='latest'/>", "closed"]);
  assert.equal(api.sessions.get(1).handle, handle);
});

test("failed writes abort without replacing the previous backing handle", async () => {
  let aborted = false;
  const api = fixture({
    showSaveFilePicker: async () => ({
      name: "new.svg",
      createWritable: async () => ({
        write: async () => {
          throw new Error("disk full");
        },
        close: async () => {
          assert.fail("must not commit failed writes");
        },
        abort: async () => {
          aborted = true;
        },
      }),
    }),
  });
  await api.run(1, 1, "new.svg", "", true);
  const result = await api.run(1, 2, "", "<svg/>", false);
  assert.equal(result.status, 2);
  assert.match(result.error, /disk full/);
  assert.equal(aborted, true);
  assert.equal(api.sessions.get(1).handle, null);
});

test("rejected SVG open does not replace the document backing", async () => {
  const old = {};
  const api = fixture({
    showOpenFilePicker: async () => [{
      getFile: async () => ({
        name: "invalid.svg",
        size: 7,
        text: async () => "not svg",
      }),
    }],
  });
  api.sessions.set(1, { handle: old });
  await api.run(1, 0, "", "", false);
  api.acceptOpen(1, false);
  assert.equal(api.sessions.get(1).handle, old);
});

test("export destination does not replace the document backing", async () => {
  const old = {};
  const api = fixture({
    showSaveFilePicker: async () => ({
      name: "export.svg",
      createWritable: async () => ({
        write: async () => {},
        close: async () => {},
      }),
    }),
  });
  api.sessions.set(1, { handle: old });
  await api.run(1, 3, "export.svg", "", true);
  assert.equal((await api.run(1, 2, "", "<svg/>", false)).status, 0);
  assert.equal(api.sessions.get(1).handle, old);
});

test("download fallback reports a copy without replacing the original handle", async () => {
  let downloads = 0;
  const original = {};
  const api = fixture();
  api.download = () => {
    ++downloads;
  };
  api.sessions.set(1, { handle: original });
  await api.run(1, 1, "copy.svg", "", true);
  const result = await api.run(1, 2, "", "<svg/>", false);
  assert.equal(result.status, 3);
  assert.equal(downloads, 1);
  assert.equal(api.sessions.get(1).handle, original);
});

test("download fallback labels unsanitized SVG blob as generic data", async () => {
  const events = [];
  const link = {
    hidden: false,
    click() {
      events.push(["click", this.href, this.download]);
    },
    remove() {
      events.push(["remove"]);
    },
  };
  const source = "<svg xmlns='http://www.w3.org/2000/svg'><script>marker()</script></svg>";
  const api = fixture({
    URL: {
      createObjectURL(blob) {
        events.push(["blob", blob.type]);
        return "blob:download-only";
      },
      revokeObjectURL(url) {
        events.push(["revoke", url]);
      },
    },
    document: {
      createElement(name) {
        assert.equal(name, "a");
        return link;
      },
      body: {
        append(node) {
          assert.equal(node, link);
          events.push(["append"]);
        },
      },
    },
    setTimeout(callback) {
      callback();
    },
  });
  api.download(source, "art.svg");
  assert.deepEqual(events, [
    ["blob", "application/octet-stream"],
    ["append"],
    ["click", "blob:download-only", "art.svg"],
    ["remove"],
    ["revoke", "blob:download-only"],
  ]);
});

const binaryFiles = [
  {
    extension: ".ai",
    product: "Adobe Illustrator",
    name: "artwork.AI",
    raw: new Uint8Array([0x25, 0x50, 0x44, 0x46, 0x2d, 0x31, 0x2e, 0x36, 0x00, 0xff]),
  },
  {
    extension: ".psd",
    product: "Adobe Photoshop",
    name: "artwork.PSD",
    raw: new Uint8Array([0x38, 0x42, 0x50, 0x53, 0x00, 0x01, 0x00, 0x00, 0x00, 0xff]),
  },
];

for (const { extension, product, name, raw } of binaryFiles) {
  test(`opening binary ${extension} preserves embedded nulls and never replaces the SVG handle`, async () => {
    const old = {};
    let pickerOptions = null;
    let saveOptions = null;
    const api = fixture({
      showOpenFilePicker: async (opts) => {
        pickerOptions = opts;
        return [{
          getFile: async () => ({
            name,
            size: raw.length,
            arrayBuffer: async () => raw.buffer,
            text: async () => {
              assert.fail(`${extension} must not be decoded as UTF-8 text`);
            },
          }),
        }];
      },
      showSaveFilePicker: async (opts) => {
        saveOptions = opts;
        return {
          name: "copy.svg",
          createWritable: async () => ({ write: async () => {}, close: async () => {} }),
        };
      },
    });
    api.sessions.set(1, { handle: old });
    const result = await api.run(1, 0, "", "", false);
    assert.equal(result.status, 0);
    assert.equal(result.name, name);
    assert.deepEqual(Array.from(result.sourceBytes), Array.from(raw));
    assert.equal(result.source, undefined);
    assert.deepEqual(JSON.parse(JSON.stringify(pickerOptions.types[0].accept)), {
      "image/svg+xml": [".svg"],
      "application/postscript": [".ai"],
      "image/vnd.adobe.photoshop": [".psd"],
    });
    api.acceptOpen(1, true);
    assert.equal(api.sessions.get(1).handle, old);
    await api.run(1, 1, "copy.svg", "", true);
    assert.deepEqual(JSON.parse(JSON.stringify(saveOptions.types[0].accept)), {
      "image/svg+xml": [".svg"],
    });
  });

  test(`oversized ${extension} files are rejected before reading arrayBuffer`, async () => {
    let read = false;
    const api = fixture({
      showOpenFilePicker: async () => [{
        getFile: async () => ({
          name: `huge${extension}`,
          size: 8 * 1024 * 1024 + 1,
          arrayBuffer: async () => {
            read = true;
            return new ArrayBuffer(0);
          },
        }),
      }],
    });
    const result = await api.run(1, 0, "", "", false);
    assert.equal(result.status, 2);
    assert.equal(result.error, `${product} files must be no larger than 8 MiB.`);
    assert.equal(read, false);
  });
}

test("a .psb file reaches the editor as bytes, so that its error names the format", async () => {
  const raw = new Uint8Array([0x38, 0x42, 0x50, 0x53, 0x00, 0x02]);
  const api = fixture({
    showOpenFilePicker: async () => [{
      getFile: async () => ({
        name: "large.psb",
        size: raw.length,
        arrayBuffer: async () => raw.buffer,
      }),
    }],
  });
  const result = await api.run(1, 0, "", "", false);
  assert.equal(result.status, 0);
  assert.deepEqual(Array.from(result.sourceBytes), Array.from(raw));
});

test("a .psb file above the size limit still gets the error that names the format", async () => {
  const api = fixture({
    showOpenFilePicker: async () => [{
      getFile: async () => ({
        name: "large.PSB",
        size: 8 * 1024 * 1024 + 1,
        arrayBuffer: async () => assert.fail("an oversized file must not be read"),
      }),
    }],
  });
  const result = await api.run(1, 0, "", "", false);
  assert.equal(result.status, 2);
  assert.equal(result.error, "PSB (version 2) large document format is not supported");
});

test("the input fallback offers every format and reads .psd files as bytes", async () => {
  const input = {
    addEventListener(type, listener) {
      if (type === "change") this.change = listener;
    },
    click() {
      this.files = [{
        name: "art.psd",
        size: 4,
        arrayBuffer: async () => new Uint8Array([56, 66, 80, 83]).buffer,
      }];
      this.change();
    },
    remove() {},
  };
  const api = fixture({
    document: { createElement: () => input, body: { append() {} } },
  });
  const result = await api.run(1, 0, "", "", false);
  assert.equal(input.accept, ".svg,.ai,.psd,image/svg+xml");
  assert.equal(result.status, 0);
  assert.deepEqual(Array.from(result.sourceBytes), [56, 66, 80, 83]);
});
