# 许可 / License

## 工具、工作流与表单

`tools/` 与 `.github/` 下的脚本、工作流和 Issue 表单复制自 MentorRecorder 主项目，与主项目一致，按
**GPL-3.0-or-later** 授权；全文见 [LICENSES/GPL-3.0-or-later.txt](LICENSES/GPL-3.0-or-later.txt)。

`templates/` 是主项目随包协议档案的逐字节副本，与主项目一样按 GPL-3.0-or-later 授权。

## 数据：CC0-1.0

`index.json`、`submissions.json` 与 `tc/`、`cn/`、`global/` 下的校准码是玩家提交的数据；`evidence-ledger.json`
与 `candidates/` 下的候选草案由玩家提交的证据摘要与新区服候选线索生成。它们都按
**[CC0 1.0 Universal](https://creativecommons.org/publicdomain/zero/1.0/legalcode)（公共领域贡献）** 发布：
任何人可以任意复制、修改、再分发，不需要署名，也不需要获得许可（维护者于 2026-09-16 决定）。

**提交即同意。** 通过 Issue 表单提交一份校准码、一份证据摘要或一份新区服候选线索，就表示同意它按 CC0-1.0 公开。
校准码里只有从客户端流量中识别出的几个报文编号，以及校准所依据的随包模板编号，不含角色、账号或任何报文正文；
证据摘要与候选线索只含软件预览过的白名单字段（见 [README.md](README.md)）。

这里不放 CC0 的全文副本，以免与官方文本不一致；以上面链接的官方文本为准。

## 副本提醒与导随宏：CC BY 4.0 / CC BY-SA 4.0

`community/` 下玩家投稿的副本提醒与导随宏**不是** CC0：每一条按作者投稿时选择的
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/legalcode) 或
[CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/legalcode) 公开，所选许可写在该条目的 `license` 字段中，
使用时需按许可署名作者。上面的 CC0 只适用于校准数据。投稿规则见 [community/README.md](community/README.md)。

---

Tools, workflows and the issue form are licensed GPL-3.0-or-later, like the MentorRecorder project they are
copied from; `templates/` are byte-for-byte copies of the project's shipped profiles under the same licence.
The submitted data — the index, the ledger and the share codes, and the evidence ledger (`evidence-ledger.json`)
and candidate drafts (`candidates/`) built from submitted evidence summaries and new-region clues — is released under
[CC0 1.0 Universal](https://creativecommons.org/publicdomain/zero/1.0/legalcode) (decided 2026-09-16);
submitting a share code, an evidence summary or a new-region clue through an issue form means agreeing to publish it
under CC0-1.0.
The duty reminders and macros under `community/` are not CC0: each entry is published under CC BY 4.0 or CC BY-SA 4.0,
as its author chose (see the entry's `license` field and [community/README.md](community/README.md)).
