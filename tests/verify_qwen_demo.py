"""Exercise two previously unseen Chinese questions through the Edge console."""
import argparse
import json
import os
from pathlib import Path

from playwright.sync_api import sync_playwright

from compare_qwen import ask, question, root, url


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--benchmark', action='store_true',
                        help='also compare the lamp question and traffic explanation with PS')
    benchmark = parser.parse_args().benchmark
    questions = ('用一句话说明为什么下雨天要带伞。', '用两句话说说植物为什么需要阳光。')
    with sync_playwright() as playwright:
        edge = Path(os.environ['ProgramFiles(x86)']) / 'Microsoft/Edge/Application/msedge.exe'
        browser = playwright.chromium.launch(executable_path=str(edge))
        page = browser.new_page()
        page.goto(url + '/llm')
        page.wait_for_function("document.querySelector('#online').classList.contains('live')")
        before = page.request.get(url + '/api/system').json()
        runs = []
        if benchmark:
            ask(page, 'ps', '只回答数字：一加一等于几？')
            explanation = '请用两句话解释为什么红绿灯能让路口更安全。'
            for mode, prompt in [('pl', question), ('ps', question), ('pl', question),
                                 ('ps', explanation), ('pl', explanation)]:
                result = ask(page, mode, prompt)
                assert page.request.get(url + '/api/system').json()['boot_id'] == before['boot_id']
                runs.append(result)
                print(mode, result['first_s'], result['timings']['predicted_per_second'],
                      result['answer'], flush=True)
        runs.extend(ask(page, 'pl', prompt) for prompt in questions)
        after = page.request.get(url + '/api/system').json()
        target = root / 'build/qwen/demo-questions.json'
        target.write_text(json.dumps(dict(board=before, after=after, runs=runs),
                                     ensure_ascii=False, indent=2), encoding='utf8')
        assert before['boot_id'] == after['boot_id'], 'board restarted'
        for result in runs:
            print(result['question'], result['answer'], flush=True)
            assert result['answer'].strip() and not result['limited'], 'answer failed to finish'
        browser.close()


if __name__ == '__main__':
    main()
