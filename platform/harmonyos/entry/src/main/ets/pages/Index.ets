import bridge from 'libmain.so';
import { common } from '@kit.AbilityKit';
import { picker } from '@kit.CoreFileKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { BusinessError } from '@kit.BasicServicesKit';

const DOMAIN = 0x0000;
const TAG = 'ReChigrosPicker';

@Entry
@Component
struct Index {
  aboutToAppear(): void {
    // The native import buttons ask for a document through this callback. The answer travels
    // back through deliverPicked, which unblocks the waiting native call. A bridge that is
    // missing only disables importing; it must never take the page down with it.
    try {
      bridge.installPicker((kind: string) => {
        this.pickDocument(kind);
      });
    } catch (error) {
      const failure = error as BusinessError;
      hilog.error(DOMAIN, TAG, 'picker bridge unavailable: %{public}s', failure.message);
    }
  }

  private suffixFilters(kind: string): Array<string> {
    if (kind === 'chart') return ['Chart|.json,.pec,.rpe'];
    if (kind === 'audio') return ['Audio|.ogg,.mp3,.wav,.m4a,.aac,.flac'];
    if (kind === 'image') return ['Image|.png,.jpg,.jpeg,.webp'];
    if (kind === 'replay') return ['Replay|.cgrp,.zip,.json'];
    if (kind === 'skin') return ['Skin|.zip,.pez'];
    return ['Chart package|.zip,.pez,.cgrp'];
  }

  private copyIntoCache(context: common.UIAbilityContext, uri: string): string {
    let name = decodeURIComponent(uri.substring(uri.lastIndexOf('/') + 1));
    if (name.length === 0) name = 'document';
    // The native side deletes this copy once the importer has consumed it, so it lives in the
    // cache directory the shared import flow already recognises.
    const directory = `${context.filesDir}/ReChigros/cache/incoming/${Date.now()}`;
    fs.mkdirSync(directory, true);
    const target = `${directory}/${name}`;
    const source = fs.openSync(uri, fs.OpenMode.READ_ONLY);
    try {
      fs.copyFileSync(source.fd, target);
    } finally {
      fs.closeSync(source);
    }
    return target;
  }

  private async pickDocument(kind: string): Promise<void> {
    let picked = '';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const documentPicker = new picker.DocumentViewPicker(context);
      const options = new picker.DocumentSelectOptions();
      options.maxSelectNumber = 1;
      options.fileSuffixFilters = this.suffixFilters(kind);
      const uris = await documentPicker.select(options);
      if (uris !== undefined && uris.length > 0) {
        picked = this.copyIntoCache(context, uris[0]);
      }
    } catch (error) {
      const failure = error as BusinessError;
      hilog.error(DOMAIN, TAG, 'picker failed: %{public}s', failure.message);
    }
    bridge.deliverPicked(picked);
  }

  build() {
    Row() {
      Column() {
        XComponent({ id: 'SDL_XComponent', type: XComponentType.SURFACE, libraryname: 'SDL3' }).id('SDL_XComponent')
      }
      .width('100%')
    }
    .height('100%')
  }
}
